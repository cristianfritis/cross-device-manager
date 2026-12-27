#include "devmgr/daemon/snapshot_service.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <utility>

#include <spdlog/spdlog.h>

#include "devmgr/daemon/atomic_file.hpp"
#include "devmgr/daemon/request_validation.hpp"
#include "devmgr/daemon/sysfs_device_probe.hpp"
#include "devmgr/services/critical_device_guard.hpp"
#include "devmgr/services/device_key.hpp"

namespace devmgr::daemon {
namespace fs = std::filesystem;

namespace {
constexpr const char* kConfigLevelNote =
    "config-level: takes effect on next boot/hotplug; loaded modules are not unloaded";

std::int64_t nowUtc() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// A modprobe.d file is devmgr-owned iff it matches devmgr-*.conf. Nothing
// else under the directory is ever captured or rewritten — the snapshot
// engine only touches state devmgr owns.
bool isDevmgrOwned(const std::string& fileName) {
    return fileName.starts_with("devmgr-") && fileName.ends_with(".conf");
}

bool isDevmgrModprobeTempFile(std::string_view fileName) {
    return fileName.starts_with("devmgr-") && fileName.ends_with(".conf.tmp");
}

bool containsKey(const std::vector<core::DisabledDeviceEntry>& entries,
                 const core::DeviceKey& key) {
    return std::ranges::any_of(entries, [&](const auto& e) { return e.key == key; });
}

// Same matching ladder as EnforcementService::sweep: live enumeration by key
// or stored path, then the raw-sysfs presence fallback. Empty => absent.
std::string resolvePathFor(const core::DisabledDeviceEntry& e,
                           const std::vector<core::Device>& all) {
    const auto match = std::ranges::find_if(all, [&](const core::Device& d) {
        return services::matchesDevice(e.key, d) || e.lastSysfsPath == d.nativeId;
    });
    if (match != all.end()) return match->nativeId;
    std::error_code ec;
    if (!e.lastSysfsPath.empty() && fs::is_directory(e.lastSysfsPath, ec)) return e.lastSysfsPath;
    return {};
}

core::Result<std::optional<std::string>> readModprobeFile(const fs::path& file) {
    const auto raw = readFileBounded(file, validation::kJsonMaxBytes);
    if (raw.kind == ReadOutcome::Kind::Absent) return std::optional<std::string>{};
    if (raw.kind == ReadOutcome::Kind::Failed) {
        const std::string msg =
            raw.err != 0
                ? ioFailureText("read modprobe file", file, raw.err)
                : "read modprobe file " + escapeForMessage(file.string()) + ": " + raw.detail;
        return tl::unexpected(core::Error{core::Error::Code::Io, msg});
    }
    if (raw.kind == ReadOutcome::Kind::TooLarge) {
        return core::makeError(
            core::Error::Code::Io,
            "read modprobe file " + escapeForMessage(file.string()) + " " + raw.detail);
    }
    if (!isValidUtf8(raw.bytes)) {
        return core::makeError(
            core::Error::Code::Io,
            escapeForMessage(file.string()) + " is not valid UTF-8; save it as UTF-8 and retry");
    }
    return std::optional<std::string>{raw.bytes};
}

}  // namespace

SnapshotService::SnapshotService(ISnapshotStore& store, StateStore& state,
                                 pal::IDeviceEnumerator& enumerator,
                                 pal::IDeviceController& controller,
                                 pal::ICriticalityProber& prober, std::string modprobeDir)
    : store_(store),
      state_(state),
      enumerator_(enumerator),
      controller_(controller),
      prober_(prober),
      modprobeDir_(std::move(modprobeDir)) {}

core::Result<core::SnapshotPayload> SnapshotService::capturePayload() const {
    core::SnapshotPayload payload;
    payload.entries = state_.entries();
    const DirListing listing = listDirectory(modprobeDir_);
    if (listing.kind == DirListing::Kind::Absent) return payload;
    if (listing.kind == DirListing::Kind::Failed) {
        const std::string msg =
            listing.err != 0 ? ioFailureText("list modprobe directory", modprobeDir_, listing.err)
                             : "list modprobe directory " + escapeForMessage(modprobeDir_) + ": " +
                                   listing.detail;
        return tl::unexpected(core::Error{core::Error::Code::Io, msg});
    }
    for (const auto& name : listing.names) {
        if (!isDevmgrOwned(name)) continue;
        const fs::path file = fs::path(modprobeDir_) / name;
        if (!isValidUtf8(name)) {
            return core::makeError(core::Error::Code::Io,
                                   "modprobe file name " + escapeForMessage(file.string()) +
                                       " is not valid UTF-8; rename it and retry");
        }
        auto content = readModprobeFile(file);
        if (!content) return tl::unexpected(content.error());
        if (*content) payload.modprobeFiles[name] = std::move(**content);
    }
    return payload;
}

core::Result<std::string> SnapshotService::create(core::SnapshotTrigger trigger,
                                                  const core::SnapshotReason& reason) {
    auto payload = capturePayload();
    if (!payload) return tl::unexpected(payload.error());
    return store_.put(*payload, trigger, reason, nowUtc());
}

core::Result<std::vector<core::SnapshotMeta>> SnapshotService::list() {
    return store_.list();
}

core::Result<void> SnapshotService::remove(const std::string& id) {
    return store_.remove(id);
}

core::Result<core::SnapshotDiff> SnapshotService::diff(const std::string& baseId,
                                                       const std::string& targetId) {
    auto base = store_.read(baseId);  // integrity first: corrupt/unknown refuse here
    if (!base) return tl::unexpected(base.error());

    core::SnapshotPayload target;
    if (targetId.empty()) {
        auto live = capturePayload();
        if (!live) return tl::unexpected(live.error());
        target = std::move(*live);
    } else {
        auto stored = store_.read(targetId);
        if (!stored) return tl::unexpected(stored.error());
        target = std::move(stored->payload);
    }

    auto diff = core::diffPayloads(base->payload, target);
    diff.baseId = baseId;
    diff.targetId = targetId;
    return diff;
}

std::vector<std::string> SnapshotService::cleanupStaleModprobeTempFiles() const {
    auto removed = cleanupTempFiles(modprobeDir_, isDevmgrModprobeTempFile);
    for (const auto& name : removed) {
        spdlog::info("removed stale modprobe temp file {}/{}", escapeForMessage(modprobeDir_),
                     escapeForMessage(name));
    }
    return removed;
}

core::Result<core::RestoreOutcome> SnapshotService::restore(const std::string& id) {
    if (state_.isDegraded()) return tl::unexpected(state_.degradedError());

    auto snap = store_.read(id);  // (1) integrity: corrupt/unknown/future all refuse here
    if (!snap) return tl::unexpected(snap.error());

    auto pre = capturePayload();
    if (!pre) return tl::unexpected(pre.error());

    // (2) Own safety snapshot BEFORE mutating anything, protecting `id` from pruning.
    auto safety =
        store_.put(*pre, core::SnapshotTrigger::Auto,
                   core::SnapshotReason{.verb = "SnapshotRestore", .subject = id}, nowUtc(), {id});
    if (!safety) return tl::unexpected(safety.error());

    core::RestoreOutcome outcome;
    outcome.snapshotId = id;
    outcome.safetySnapshotId = *safety;

    // (3) Pre-commit steps (B20): clean stale devmgr-*.conf.tmp files, rewrite
    // modprobe.d, and re-enable entries removed by the restore BEFORE replacing
    // state.json. If the daemon crashes before state.json commits, state.json
    // still holds `pre`, so the startup sweep stays consistent and rerunning
    // SnapshotRestore(id) sees `pre` and converges from any boundary.
    (void)cleanupStaleModprobeTempFiles();
    writeBackModprobe(*pre, snap->payload, outcome.items);
    reEnableRemoved(*pre, snap->payload, outcome.items);

    // (4) Commit point: replace state.json atomically.
    const WriteOutcome replaced = state_.replaceAll(snap->payload.entries);
    if (replaced.kind == WriteOutcome::Kind::NotWritten) {
        const std::string msg = "restore of " + core::snapshotShortId(id) +
                                " could not commit state.json (" + replaced.error.message +
                                "); pre-commit modprobe/re-enable steps may have run (safety "
                                "snapshot " +
                                core::snapshotShortId(*safety) +
                                "); fix the disk error and rerun SnapshotRestore";
        spdlog::warn("{}", msg);
        return core::makeError(core::Error::Code::Io, msg);
    }

    // (5) Post-commit hardware convergence: re-apply entries desired in target.
    // A crash here leaves state.json at target, so the startup sweep or
    // rerunning SnapshotRestore(id) converges the remaining disables.
    reApplyRestored(outcome.items);

    if (replaced.kind == WriteOutcome::Kind::WrittenNotDurable) {
        const std::string msg = "restore of " + core::snapshotShortId(id) +
                                " applied (safety snapshot " + core::snapshotShortId(*safety) +
                                "), but state.json durability is not confirmed (" +
                                replaced.error.message + ")";
        spdlog::warn("{}", msg);
        return core::makeError(core::Error::Code::Io, msg);
    }
    return outcome;
}

void SnapshotService::writeBackModprobe(const core::SnapshotPayload& pre,
                                        const core::SnapshotPayload& target,
                                        std::vector<core::RestoreItemOutcome>& items) {
    for (const auto& [name, content] : pre.modprobeFiles) {
        if (target.modprobeFiles.contains(name)) continue;
        std::error_code ec;
        fs::remove(fs::path(modprobeDir_) / name, ec);
        items.push_back({.subject = name,
                         .action = "modprobe-remove",
                         .status = ec ? "failed" : "ok",
                         .detail = ec ? ec.message() : kConfigLevelNote});
    }
    for (const auto& [name, content] : target.modprobeFiles) {
        const auto pretty = pre.modprobeFiles.find(name);
        if (pretty != pre.modprobeFiles.end() && pretty->second == content) continue;
        auto written = atomicWriteFile(fs::path(modprobeDir_), name, content).toResult();
        items.push_back({.subject = name,
                         .action = "modprobe-write",
                         .status = written ? "ok" : "failed",
                         .detail = written ? kConfigLevelNote : written.error().message});
    }
}

void SnapshotService::reEnableRemoved(const core::SnapshotPayload& pre,
                                      const core::SnapshotPayload& target,
                                      std::vector<core::RestoreItemOutcome>& items) {
    auto enumerated = enumerator_.enumerate();
    const std::vector<core::Device> all = enumerated ? *enumerated : std::vector<core::Device>{};
    for (const auto& e : pre.entries) {
        if (containsKey(target.entries, e.key)) continue;
        const std::string path = resolvePathFor(e, all);
        if (path.empty()) {
            items.push_back({.subject = e.lastSysfsPath,
                             .action = "re-enable",
                             .status = "device-absent",
                             .detail = "device not present; nothing to re-enable"});
            continue;
        }
        auto applied = controller_.setEnabled(path, true, e.lastDriver);
        items.push_back({.subject = path,
                         .action = "re-enable",
                         .status = applied ? "ok" : "failed",
                         .detail = applied ? "" : applied.error().message});
    }
}

void SnapshotService::reApplyRestored(std::vector<core::RestoreItemOutcome>& items) {
    auto enumerated = enumerator_.enumerate();
    const std::vector<core::Device> all = enumerated ? *enumerated : std::vector<core::Device>{};
    for (const auto& e : state_.entries()) {
        // Same matching ladder as EnforcementService::sweep: live enumeration
        // by key or stored path, then the raw-sysfs fallback.
        const auto match = std::ranges::find_if(all, [&](const core::Device& d) {
            return services::matchesDevice(e.key, d) || e.lastSysfsPath == d.nativeId;
        });
        core::Device device;
        if (match != all.end()) {
            device = *match;
        } else {
            std::error_code ec;
            if (e.lastSysfsPath.empty() || !fs::is_directory(e.lastSysfsPath, ec)) {
                items.push_back(
                    {.subject = e.lastSysfsPath,
                     .action = "re-apply-disable",
                     .status = "device-absent",
                     .detail = "device not present; enforcement re-applies on hotplug"});
                continue;
            }
            device = deviceFromSysfs(e.lastSysfsPath);
        }
        items.push_back(reApplyOne(e, device));
    }
}

core::RestoreItemOutcome SnapshotService::reApplyOne(const core::DisabledDeviceEntry& entry,
                                                     const core::Device& device) {
    const bool needsApply = entry.mechanism == "authorized"
                                ? device.status != core::DeviceStatus::Disabled
                                : device.boundDriver.has_value();
    if (!needsApply)
        return {.subject = device.nativeId,
                .action = "re-apply-disable",
                .status = "ok",
                .detail = "already in desired state"};

    // Guard re-check on EVERY re-apply (enforcement discipline): topology may
    // have changed since the snapshot was taken. Refusal is reported, never
    // bypassed — the entry stays, marked guard-suspended.
    auto facts = prober_.probe();
    if (!facts)
        return {.subject = device.nativeId,
                .action = "re-apply-disable",
                .status = "failed",
                .detail = "criticality probe failed: " + facts.error().message};
    const auto verdict = services::evaluateDisable(*facts, device.nativeId);
    if (!verdict.allowed) {
        if (auto r = state_.setGuardSuspended(entry.key, true).toResult(); !r) {
            return {
                .subject = device.nativeId,
                .action = "re-apply-disable",
                .status = "failed",
                .detail = "guard refused (" + verdict.reason + ") and suspension not persisted"};
        }
        return {.subject = device.nativeId,
                .action = "re-apply-disable",
                .status = "guard-refused",
                .detail = verdict.reason};
    }

    auto applied = controller_.setEnabled(device.nativeId, false, "");
    if (!applied)
        return {.subject = device.nativeId,
                .action = "re-apply-disable",
                .status = "failed",
                .detail = applied.error().message};
    if (entry.lastSysfsPath != device.nativeId)
        (void)state_.setLastSysfsPath(entry.key, device.nativeId).toResult();
    if (entry.guardSuspended) (void)state_.setGuardSuspended(entry.key, false).toResult();
    return {.subject = device.nativeId, .action = "re-apply-disable", .status = "ok", .detail = ""};
}

}  // namespace devmgr::daemon
