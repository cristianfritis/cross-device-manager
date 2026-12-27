#include "devmgr/daemon/snapshot_store.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "devmgr/core/sha256.hpp"
#include "devmgr/daemon/atomic_file.hpp"
#include "devmgr/daemon/entry_json.hpp"
#include "devmgr/daemon/request_validation.hpp"

namespace devmgr::daemon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::size_t kSnapshotIdHexLen = 64;
constexpr std::size_t kHeadMaxBytes = 128;

enum class VersionClass : std::uint8_t { Current, Future, Invalid };

bool isValidSnapshotId(std::string_view text) {
    if (text.size() != kSnapshotIdHexLen) return false;
    return std::ranges::all_of(
        text, [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

VersionClass classifyFormatVersion(const json& doc) {
    if (!doc.is_object() || !doc.contains("formatVersion")) return VersionClass::Invalid;
    const json& ver = doc["formatVersion"];
    if (!ver.is_number_integer()) return VersionClass::Invalid;
    if (ver.is_number_unsigned()) {
        const auto v = ver.get<std::uint64_t>();
        if (v == static_cast<std::uint64_t>(core::kSnapshotFormatVersion))
            return VersionClass::Current;
        return v > static_cast<std::uint64_t>(core::kSnapshotFormatVersion) ? VersionClass::Future
                                                                            : VersionClass::Invalid;
    }
    const auto v = ver.get<std::int64_t>();
    if (v == static_cast<std::int64_t>(core::kSnapshotFormatVersion)) return VersionClass::Current;
    return v > static_cast<std::int64_t>(core::kSnapshotFormatVersion) ? VersionClass::Future
                                                                       : VersionClass::Invalid;
}

json payloadToJson(const core::SnapshotPayload& payload) {
    json entries = json::array();
    for (const auto& e : payload.entries) entries.push_back(entryToJson(e));
    return json{{"entries", std::move(entries)}, {"modprobe_files", payload.modprobeFiles}};
}

core::SnapshotPayload payloadFromJson(const json& j) {  // throws json::exception on bad shape
    core::SnapshotPayload payload;
    for (const auto& e : j.at("entries")) payload.entries.push_back(entryFromJson(e));
    payload.modprobeFiles = j.at("modprobe_files").get<std::map<std::string, std::string>>();
    return payload;
}

// Canonical payload serialization the id hashes over: compact dump of the
// payload object. nlohmann::json objects iterate in sorted key order, so the
// same payload always serializes to the same bytes.
std::string canonicalPayload(const core::SnapshotPayload& payload) {
    return payloadToJson(payload).dump();
}

std::string snapshotFileName(const std::string& id) {
    return id + ".json";
}

std::optional<std::string> stringField(const json& doc, const char* key) {
    if (doc.is_object() && doc.contains(key) && doc[key].is_string())
        return doc[key].get<std::string>();
    return std::nullopt;
}

// Best-effort meta from a document that failed integrity or format checks:
// pull whatever fields parse, fall back to defaults. Never throws.
core::SnapshotMeta bestEffortMeta(const json& doc, const std::string& fallbackId) {
    core::SnapshotMeta meta;
    meta.id = stringField(doc, "id").value_or(fallbackId);
    meta.parent = stringField(doc, "parent");
    if (doc.is_object() && doc.contains("createdAtUtc") && doc["createdAtUtc"].is_number_integer())
        meta.createdAtUtc = doc["createdAtUtc"];
    if (const auto t = core::snapshotTriggerFrom(stringField(doc, "trigger").value_or("")))
        meta.trigger = *t;
    const json reason = doc.is_object() && doc.contains("reason") ? doc["reason"] : json();
    meta.reason.verb = stringField(reason, "verb").value_or("");
    meta.reason.subject = stringField(reason, "subject").value_or("");
    return meta;
}

std::optional<std::string> recoverValidParent(const json& doc, const std::string& selfId) {
    if (!doc.is_object()) return std::nullopt;
    auto parent = stringField(doc, "parent");
    if (!parent || *parent == selfId || !isValidSnapshotId(*parent)) return std::nullopt;
    return parent;
}

json parseJsonBounded(const fs::path& file) {
    const auto raw = readFileBounded(file, validation::kJsonMaxBytes);
    if (raw.kind != ReadOutcome::Kind::Bytes) return {json::value_t::discarded};
    return json::parse(raw.bytes, nullptr, /*allow_exceptions=*/false);
}

// "abc123.json" -> "abc123"; "abc123.json.bad-17..." -> "abc123".
std::string idFromFileName(const std::string& name) {
    return name.substr(0, name.find(".json"));
}

std::string trimAsciiWhitespace(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\n' ||
                             text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\n' ||
                             text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

// Newest first: the HEAD->parent chain is authoritative for reachable
// snapshots; anything off-chain (orphans, corrupt, unsupported) follows,
// ordered by timestamp. A visited set guards against malformed cycles.
std::vector<core::SnapshotMeta> orderNewestFirst(std::vector<core::SnapshotMeta> metas,
                                                 std::optional<std::string> headId) {
    std::vector<core::SnapshotMeta> ordered;
    std::unordered_map<std::string, std::size_t> byId;
    for (std::size_t i = 0; i < metas.size(); ++i) byId.emplace(metas[i].id, i);
    std::unordered_set<std::string> taken;
    if (headId) {
        std::string id = *headId;
        while (taken.insert(id).second) {  // insert fails on revisit — cycle
            const auto it = byId.find(id);
            if (it == byId.end()) break;  // dangling parent (pruned) — tolerated
            ordered.push_back(metas[it->second]);
            const std::optional<std::string>& parent = metas[it->second].parent;
            if (!parent) break;
            id = *parent;
        }
    }
    std::vector<core::SnapshotMeta> rest;
    for (auto& m : metas)
        if (!taken.contains(m.id)) rest.push_back(std::move(m));
    std::ranges::stable_sort(
        rest, [](const auto& a, const auto& b) { return a.createdAtUtc > b.createdAtUtc; });
    ordered.insert(ordered.end(), std::make_move_iterator(rest.begin()),
                   std::make_move_iterator(rest.end()));
    return ordered;
}

core::Result<std::string> serializeBoundedDoc(const json& doc) {
    std::string text;
    try {
        text = doc.dump(2);
    } catch (const nlohmann::json::type_error&) {
        return core::makeError(core::Error::Code::Io, "snapshot payload is not valid UTF-8");
    }
    if (text.size() > validation::kJsonMaxBytes) {
        return core::makeError(core::Error::Code::Io,
                               "snapshot would be " + std::to_string(text.size()) +
                                   " bytes; limit " + std::to_string(validation::kJsonMaxBytes));
    }
    return text;
}

json makeSnapshotDoc(const std::string& id, const std::optional<std::string>& parent,
                     std::int64_t createdAtUtc, core::SnapshotTrigger trigger,
                     const core::SnapshotReason& reason, const json& payloadJson) {
    return json{{"formatVersion", core::kSnapshotFormatVersion},
                {"id", id},
                {"parent", parent ? json(*parent) : json(nullptr)},
                {"createdAtUtc", createdAtUtc},
                {"trigger", core::to_string(trigger)},
                {"reason", {{"verb", reason.verb}, {"subject", reason.subject}}},
                {"payload", payloadJson}};
}

core::Result<void> checkWriteOutcome(const WriteOutcome& w, const std::string& id) {
    if (w.kind == WriteOutcome::Kind::Durable) return {};
    if (w.kind == WriteOutcome::Kind::NotWritten) return tl::unexpected(w.error);
    return core::makeError(core::Error::Code::Io,
                           "snapshot " + core::snapshotShortId(id) +
                               " written, but its durability is not confirmed (" + w.error.message +
                               "); mutation refused");
}

struct ParsedStoreNames {
    std::vector<std::string> jsonIds;
    std::map<std::string, std::vector<std::string>> badById;
};

ParsedStoreNames collectStoreNames(const std::vector<std::string>& names) {
    ParsedStoreNames parsed;
    for (const auto& name : names) {
        if (name == "HEAD" || name.ends_with(".tmp")) continue;
        if (name.find(".bad-") != std::string::npos) {
            parsed.badById[idFromFileName(name)].push_back(name);
            continue;
        }
        if (name.ends_with(".json")) {
            std::string id = idFromFileName(name);
            if (!id.empty()) parsed.jsonIds.push_back(std::move(id));
        }
    }
    return parsed;
}

core::Result<void> reuseOrPromoteHealthy(const std::string& dir, const std::string& id,
                                         const core::SnapshotMeta& meta,
                                         core::SnapshotTrigger trigger,
                                         const core::SnapshotReason& reason,
                                         const json& payloadJson) {
    if (auto synced = syncFileAndDir(dir, snapshotFileName(id)); !synced) return synced;
    if (trigger == core::SnapshotTrigger::Manual && meta.trigger == core::SnapshotTrigger::Auto) {
        const core::SnapshotReason promotedReason{.verb = "", .subject = reason.subject};
        auto docText = serializeBoundedDoc(makeSnapshotDoc(meta.id, meta.parent, meta.createdAtUtc,
                                                           core::SnapshotTrigger::Manual,
                                                           promotedReason, payloadJson));
        if (!docText) return tl::unexpected(docText.error());
        return checkWriteOutcome(atomicWriteFile(dir, snapshotFileName(id), *docText), id);
    }
    return {};
}

core::Result<void> writeSnapshotDoc(const std::string& dir, const std::string& id,
                                    const std::optional<std::string>& parent,
                                    std::int64_t createdAtUtc, core::SnapshotTrigger trigger,
                                    const core::SnapshotReason& reason, const json& payloadJson) {
    auto docText = serializeBoundedDoc(
        makeSnapshotDoc(id, parent, createdAtUtc, trigger, reason, payloadJson));
    if (!docText) return tl::unexpected(docText.error());
    return checkWriteOutcome(atomicWriteFile(dir, snapshotFileName(id), *docText), id);
}

bool isSnapshotTempFile(std::string_view name) {
    return name == "HEAD.tmp" || name.ends_with(".json.tmp");
}

}  // namespace

JsonSnapshotStore::JsonSnapshotStore(std::string dirPath) : dir_(std::move(dirPath)) {}

core::Result<std::optional<std::string>> JsonSnapshotStore::headLocked() const {
    const fs::path file = fs::path(dir_) / "HEAD";
    const auto raw = readFileBounded(file, kHeadMaxBytes);
    if (raw.kind == ReadOutcome::Kind::Absent) return std::optional<std::string>{};
    if (raw.kind == ReadOutcome::Kind::Failed) {
        const std::string msg =
            raw.err != 0 ? ioFailureText("read HEAD", file, raw.err)
                         : "read HEAD " + escapeForMessage(file.string()) + ": " + raw.detail;
        return tl::unexpected(core::Error{core::Error::Code::Io, msg});
    }
    if (raw.kind == ReadOutcome::Kind::TooLarge) {
        return core::makeError(core::Error::Code::Io,
                               "read HEAD " + escapeForMessage(file.string()) + " " + raw.detail);
    }
    std::string trimmed = trimAsciiWhitespace(raw.bytes);
    if (trimmed.empty()) return std::optional<std::string>{};
    if (!isValidSnapshotId(trimmed)) {
        spdlog::warn("ignoring non-id HEAD at {} ({} bytes)", escapeForMessage(file.string()),
                     trimmed.size());
        return std::optional<std::string>{};
    }
    return std::optional<std::string>{std::move(trimmed)};
}

core::Result<std::optional<std::string>> JsonSnapshotStore::head() {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return headLocked();
}

JsonSnapshotStore::ReadResult JsonSnapshotStore::readMissingLocked(const std::string& id) const {
    const auto listing = listDirectory(dir_);
    if (listing.kind == DirListing::Kind::Failed) {
        return {core::makeError(core::Error::Code::Io,
                                ioFailureText("list snapshots", dir_, listing.err)),
                ReadResult::Disposition::Untouched, std::nullopt, std::nullopt};
    }
    const std::string badPrefix = snapshotFileName(id) + ".bad-";
    for (const auto& other : listing.names) {
        if (other.starts_with(badPrefix)) {
            std::string msg = "snapshot ";
            msg += id;
            msg += " is corrupt, quarantined as ";
            msg += other;
            return {core::makeError(core::Error::Code::Io, std::move(msg)),
                    ReadResult::Disposition::Absent, std::nullopt, std::nullopt};
        }
    }
    return {core::makeError(core::Error::Code::NotFound, "no snapshot " + id),
            ReadResult::Disposition::Absent, std::nullopt, std::nullopt};
}

JsonSnapshotStore::ReadResult JsonSnapshotStore::quarantineInvalidLocked(
    const std::string& id, const char* what, core::SnapshotMeta fallbackMeta,
    const std::optional<std::string>& recoveredParent) const {
    const auto q = quarantineFile(dir_, snapshotFileName(id));
    if (!q) {
        fallbackMeta.health = core::SnapshotHealth::Unsupported;
        std::string msg = "snapshot ";
        msg += id;
        msg += ' ';
        msg += what;
        msg += " and quarantine failed (";
        msg += q.error().message;
        msg += ')';
        return {core::makeError(core::Error::Code::Io, std::move(msg)),
                ReadResult::Disposition::Untouched, recoveredParent, std::move(fallbackMeta)};
    }
    std::string msg = "snapshot ";
    msg += id;
    msg += ' ';
    msg += what;
    msg += ", quarantined as ";
    msg += *q;
    return {core::makeError(core::Error::Code::Io, std::move(msg)),
            ReadResult::Disposition::Quarantined, recoveredParent, std::nullopt};
}

JsonSnapshotStore::ReadResult JsonSnapshotStore::readLocked(const std::string& id) {
    const std::string name = snapshotFileName(id);
    const fs::path file = fs::path(dir_) / name;
    const auto raw = readFileBounded(file, validation::kJsonMaxBytes);
    if (raw.kind == ReadOutcome::Kind::Absent) return readMissingLocked(id);
    if (raw.kind == ReadOutcome::Kind::Failed || raw.kind == ReadOutcome::Kind::TooLarge) {
        core::SnapshotMeta meta = bestEffortMeta(json(), id);
        meta.health = core::SnapshotHealth::Unsupported;
        const std::string msg =
            (raw.kind == ReadOutcome::Kind::Failed && raw.err != 0)
                ? ioFailureText("read snapshot", file, raw.err)
                : "read snapshot " + escapeForMessage(file.string()) + ": " + raw.detail;
        return {core::makeError(core::Error::Code::Io, msg), ReadResult::Disposition::Untouched,
                std::nullopt, meta};
    }

    const json doc = json::parse(raw.bytes, nullptr, /*allow_exceptions=*/false);
    const auto recoveredParent = recoverValidParent(doc, id);
    const VersionClass verClass = classifyFormatVersion(doc);
    if (verClass == VersionClass::Future) {
        core::SnapshotMeta meta = bestEffortMeta(doc, id);
        meta.health = core::SnapshotHealth::Unsupported;
        return {core::makeError(core::Error::Code::Unsupported,
                                "snapshot " + id + " has a newer formatVersion; not touching it"),
                ReadResult::Disposition::Untouched, recoveredParent, meta};
    }
    if (verClass == VersionClass::Invalid)
        return quarantineInvalidLocked(id, "is corrupt", bestEffortMeta(doc, id), recoveredParent);

    core::Snapshot snap;
    try {
        snap.payload = payloadFromJson(doc.at("payload"));
        snap.meta = bestEffortMeta(doc, id);
    } catch (const nlohmann::json::exception&) {
        return quarantineInvalidLocked(id, "is corrupt", bestEffortMeta(doc, id), recoveredParent);
    }
    if (core::sha256Hex(canonicalPayload(snap.payload)) != id || snap.meta.id != id)
        return quarantineInvalidLocked(id, "failed its integrity check", bestEffortMeta(doc, id),
                                       recoveredParent);
    snap.meta.health = core::SnapshotHealth::Ok;
    snap.meta.entryCount = snap.payload.entries.size();
    snap.meta.modprobeFileCount = snap.payload.modprobeFiles.size();
    return {std::move(snap), ReadResult::Disposition::Healthy, recoveredParent, std::nullopt};
}

core::Result<std::string> JsonSnapshotStore::put(const core::SnapshotPayload& payload,
                                                 core::SnapshotTrigger trigger,
                                                 const core::SnapshotReason& reason,
                                                 std::int64_t createdAtUtc,
                                                 const std::set<std::string>& protectedIds) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    json payloadJson;
    std::string canonical;
    try {
        payloadJson = payloadToJson(payload);
        canonical = payloadJson.dump();
    } catch (const nlohmann::json::type_error&) {
        return core::makeError(core::Error::Code::Io, "snapshot payload is not valid UTF-8");
    }
    std::string id = core::sha256Hex(canonical);

    auto headId = headLocked();
    if (!headId) return tl::unexpected(headId.error());
    const std::optional<std::string>& headOpt = *headId;

    if (auto preSize = serializeBoundedDoc(
            makeSnapshotDoc(id, std::nullopt, createdAtUtc, trigger, reason, payloadJson));
        !preSize)
        return tl::unexpected(preSize.error());

    ReadResult existing = readLocked(id);
    if (existing.disposition == ReadResult::Disposition::Untouched)
        return tl::unexpected(existing.snap.error());

    const bool wroteNewFile = existing.disposition != ReadResult::Disposition::Healthy;
    const auto parent = (headOpt && *headOpt == id) ? existing.recoveredParent : headOpt;
    core::Result<void> bodyRes =
        wroteNewFile
            ? writeSnapshotDoc(dir_, id, parent, createdAtUtc, trigger, reason, payloadJson)
            : reuseOrPromoteHealthy(dir_, id, existing.snap->meta, trigger, reason, payloadJson);
    if (!bodyRes) return tl::unexpected(bodyRes.error());

    if (!headOpt || *headOpt != id) {
        if (auto w = checkWriteOutcome(atomicWriteFile(dir_, "HEAD", id + "\n"), id); !w)
            return tl::unexpected(w.error());
    }
    if (wroteNewFile) {
        std::set<std::string> keep = protectedIds;
        keep.insert(id);
        pruneLocked(keep);
    }
    return id;
}

void JsonSnapshotStore::pruneLocked(const std::set<std::string>& keep) {
    auto headId = headLocked();
    if (!headId) return;
    auto metas = scanLocked();
    if (!metas) return;
    auto ordered = orderNewestFirst(std::move(*metas), *headId);

    // M1: rank automatic snapshots by recency (createdAtUtc descending,
    // breaking ties by HEAD-chain order) rather than HEAD-chain-first, so a
    // recent off-chain SnapshotRestore safety snapshot is not pruned ahead of
    // older on-chain automatic snapshots. HEAD itself is always protected.
    std::vector<core::SnapshotMeta> autos;
    for (auto& m : ordered) {
        if (m.health != core::SnapshotHealth::Ok || m.trigger != core::SnapshotTrigger::Auto)
            continue;  // manual snapshots exempt; corrupt/unsupported never auto-deleted
        autos.push_back(std::move(m));
    }
    std::ranges::stable_sort(
        autos, [](const auto& a, const auto& b) { return a.createdAtUtc > b.createdAtUtc; });

    std::size_t autosSeen = 0;
    for (const auto& m : autos) {
        if (++autosSeen <= kKeepAutoSnapshots) continue;
        if (keep.contains(m.id) || (*headId && *headId == m.id)) continue;
        // Deleting the parent of the oldest survivor leaves a dangling parent
        // id; list() tolerates that by design.
        std::error_code ec;
        fs::remove(fs::path(dir_) / snapshotFileName(m.id), ec);
    }
}

std::vector<std::string> JsonSnapshotStore::cleanupStaleTempFiles() {
    const std::scoped_lock<std::mutex> lock(mutex_);
    auto removed = cleanupTempFiles(dir_, isSnapshotTempFile);
    for (const auto& name : removed) {
        spdlog::info("removed stale snapshot temp file {}/{}", escapeForMessage(dir_),
                     escapeForMessage(name));
    }
    return removed;
}

core::Result<core::Snapshot> JsonSnapshotStore::read(const std::string& id) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    return readLocked(id).snap;
}

core::Result<std::vector<core::SnapshotMeta>> JsonSnapshotStore::scanLocked() {
    const auto listing = listDirectory(dir_);
    if (listing.kind == DirListing::Kind::Absent) return std::vector<core::SnapshotMeta>{};
    if (listing.kind == DirListing::Kind::Failed) {
        return core::makeError(core::Error::Code::Io,
                               ioFailureText("list snapshots", dir_, listing.err));
    }

    const ParsedStoreNames parsed = collectStoreNames(listing.names);
    std::vector<core::SnapshotMeta> metas;
    std::unordered_set<std::string> handledIds;
    for (const auto& id : parsed.jsonIds) {
        handledIds.insert(id);
        metas.push_back(scanOneLocked(id));
    }
    for (const auto& [id, badNames] : parsed.badById) {
        if (handledIds.contains(id)) continue;
        auto meta = bestEffortMeta(parseJsonBounded(fs::path(dir_) / badNames.front()), id);
        meta.health = core::SnapshotHealth::Corrupt;
        metas.push_back(std::move(meta));
    }
    return metas;
}

core::SnapshotMeta JsonSnapshotStore::scanOneLocked(const std::string& id) {
    ReadResult res = readLocked(id);
    if (res.snap) return res.snap->meta;
    if (res.disposition == ReadResult::Disposition::Untouched) {
        if (res.untouchedMeta) return *res.untouchedMeta;
        auto meta = bestEffortMeta(json(), id);
        meta.health = core::SnapshotHealth::Unsupported;
        return meta;
    }
    auto meta = bestEffortMeta(json(), id);
    meta.health = core::SnapshotHealth::Corrupt;
    return meta;
}

core::Result<std::vector<core::SnapshotMeta>> JsonSnapshotStore::list() {
    const std::scoped_lock<std::mutex> lock(mutex_);
    auto metas = scanLocked();
    if (!metas) return tl::unexpected(metas.error());
    auto headId = headLocked();
    if (!headId) return tl::unexpected(headId.error());
    return orderNewestFirst(std::move(*metas), *headId);
}

core::Result<void> JsonSnapshotStore::remove(const std::string& id) {
    const std::scoped_lock<std::mutex> lock(mutex_);
    ReadResult res = readLocked(id);
    if (!res.snap) return tl::unexpected(res.snap.error());
    auto headId = headLocked();
    if (!headId) return tl::unexpected(headId.error());
    const std::optional<std::string>& headOpt = *headId;
    if (headOpt && *headOpt == id) {
        const std::string next = res.snap->meta.parent.value_or("");
        if (auto w = atomicWriteFile(dir_, "HEAD", next.empty() ? "" : next + "\n").toResult(); !w)
            return w;
    }
    std::error_code ec;
    fs::remove(fs::path(dir_) / snapshotFileName(id), ec);
    if (ec) return core::makeError(core::Error::Code::Io, "delete failed: " + ec.message());
    return {};
}

}  // namespace devmgr::daemon
