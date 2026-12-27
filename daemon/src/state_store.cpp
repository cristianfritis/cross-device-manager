#include "devmgr/daemon/state_store.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <utility>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "devmgr/daemon/atomic_file.hpp"
#include "devmgr/daemon/entry_json.hpp"
#include "devmgr/daemon/request_validation.hpp"
#include "devmgr/services/device_key.hpp"

namespace devmgr::daemon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr int kStateFormatVersion = 1;

bool isVersionOne(const json& doc) {
    if (!doc.contains("version")) return false;
    const json& ver = doc["version"];
    if (!ver.is_number_integer()) return false;
    if (ver.is_number_unsigned()) {
        return ver.get<std::uint64_t>() == static_cast<std::uint64_t>(kStateFormatVersion);
    }
    return ver.get<std::int64_t>() == static_cast<std::int64_t>(kStateFormatVersion);
}

core::Error makeDegradedError(const std::string& reason) {
    return {core::Error::Code::Io, "state.json could not be loaded (" + reason +
                                       "); repair or restore the file and restart devmgrd"};
}

core::Result<void> stateLoadError(const fs::path& file, const std::string& reason) {
    return core::makeError(core::Error::Code::Io,
                           "cannot load " + escapeForMessage(file.string()) + ": " + reason);
}

bool isStateTempFile(std::string_view name) {
    return name == "state.json.tmp";
}

}  // namespace

StateStore::StateStore(std::string dirPath) : dir_(std::move(dirPath)) {}

core::Result<void> StateStore::load() {
    const std::scoped_lock<std::mutex> lock(mutex_);
    entries_.clear();
    degradedReason_.reset();
    for (const auto& removed : cleanupTempFiles(dir_, isStateTempFile)) {
        spdlog::info("removed stale temp file {}/{}", escapeForMessage(dir_),
                     escapeForMessage(removed));
    }
    auto fail = [&](core::Error err) -> core::Result<void> {
        degradedReason_ = err.message;
        return tl::unexpected(std::move(err));
    };
    const fs::path file = fs::path(dir_) / "state.json";
    const auto raw = readFileBounded(file, validation::kJsonMaxBytes);
    if (raw.kind == ReadOutcome::Kind::Absent) return {};
    if (raw.kind == ReadOutcome::Kind::Failed) {
        const std::string msg =
            raw.err != 0 ? ioFailureText("read state", file, raw.err)
                         : "read state " + escapeForMessage(file.string()) + ": " + raw.detail;
        return fail(core::Error{core::Error::Code::Io, msg});
    }
    if (raw.kind == ReadOutcome::Kind::TooLarge) {
        return fail(
            core::Error{core::Error::Code::Io,
                        "read state " + escapeForMessage(file.string()) + " " + raw.detail});
    }

    const json doc = json::parse(raw.bytes, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) return fail(stateLoadError(file, "invalid JSON").error());
    if (!doc.is_object()) return fail(stateLoadError(file, "root must be a JSON object").error());
    if (!isVersionOne(doc))
        return fail(stateLoadError(file, "unsupported or invalid version").error());
    if (!doc.contains("entries") || !doc["entries"].is_array())
        return fail(stateLoadError(file, "missing or non-array entries").error());

    std::vector<core::DisabledDeviceEntry> parsed;
    try {
        for (const auto& j : doc["entries"]) parsed.push_back(entryFromJson(j));
    } catch (const nlohmann::json::exception& e) {
        return fail(stateLoadError(file, std::string("invalid entry: ") + e.what()).error());
    }
    entries_ = std::move(parsed);
    return {};
}

bool StateStore::isDegraded() const {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return degradedReason_.has_value();
}

std::optional<std::string> StateStore::loadError() const {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return degradedReason_;
}

core::Error StateStore::degradedError() const {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return makeDegradedError(degradedReason_.value_or("unknown load failure"));
}

WriteOutcome StateStore::commit(std::vector<core::DisabledDeviceEntry> next) {
    if (degradedReason_) {
        return {.kind = WriteOutcome::Kind::NotWritten,
                .error = makeDegradedError(*degradedReason_)};
    }
    std::string serialized;
    try {
        json doc{{"version", kStateFormatVersion}, {"entries", json::array()}};
        for (const auto& e : next) doc["entries"].push_back(entryToJson(e));
        serialized = doc.dump(2);
    } catch (const nlohmann::json::exception& e) {
        return {.kind = WriteOutcome::Kind::NotWritten,
                .error = {core::Error::Code::Io,
                          std::string("cannot serialize state.json: ") + e.what()}};
    }
    if (serialized.size() > validation::kJsonMaxBytes) {
        return {.kind = WriteOutcome::Kind::NotWritten,
                .error = {core::Error::Code::Io,
                          "state.json would be " + std::to_string(serialized.size()) +
                              " bytes; limit " + std::to_string(validation::kJsonMaxBytes)}};
    }
    const WriteOutcome outcome = atomicWriteFile(fs::path(dir_), "state.json", serialized);
    if (outcome.kind == WriteOutcome::Kind::NotWritten) return outcome;
    entries_ = std::move(next);
    return outcome;
}

WriteOutcome StateStore::upsert(const core::DisabledDeviceEntry& entry) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    auto next = entries_;
    bool updated = false;
    for (auto& e : next) {
        if (e.key == entry.key) {
            e = entry;
            updated = true;
            break;
        }
    }
    if (!updated) next.push_back(entry);
    return commit(std::move(next));
}

WriteOutcome StateStore::remove(const core::DeviceKey& key) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    auto next = entries_;
    std::erase_if(next, [&](const auto& e) { return e.key == key; });
    return commit(std::move(next));
}

WriteOutcome StateStore::replaceAll(std::vector<core::DisabledDeviceEntry> entries) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return commit(std::move(entries));
}

WriteOutcome StateStore::setGuardSuspended(const core::DeviceKey& key, bool suspended) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    if (degradedReason_) {
        return {.kind = WriteOutcome::Kind::NotWritten,
                .error = makeDegradedError(*degradedReason_)};
    }
    auto next = entries_;
    for (auto& e : next) {
        if (e.key == key) {
            e.guardSuspended = suspended;
            return commit(std::move(next));
        }
    }
    return {.kind = WriteOutcome::Kind::NotWritten,
            .error = {core::Error::Code::NotFound, "no entry for key"}};
}

WriteOutcome StateStore::setLastSysfsPath(const core::DeviceKey& key, const std::string& path) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    if (degradedReason_) {
        return {.kind = WriteOutcome::Kind::NotWritten,
                .error = makeDegradedError(*degradedReason_)};
    }
    auto next = entries_;
    for (auto& e : next) {
        if (e.key == key) {
            e.lastSysfsPath = path;
            return commit(std::move(next));
        }
    }
    return {.kind = WriteOutcome::Kind::NotWritten,
            .error = {core::Error::Code::NotFound, "no entry for key"}};
}

std::vector<core::DisabledDeviceEntry> StateStore::entries() const {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return entries_;
}

std::optional<core::DisabledDeviceEntry> StateStore::findFor(const core::Device& device) const {
    const std::scoped_lock<std::mutex> lock(mutex_);
    for (const auto& e : entries_) {
        if (services::matchesDevice(e.key, device) || e.lastSysfsPath == device.nativeId) return e;
    }
    return std::nullopt;
}

}  // namespace devmgr::daemon
