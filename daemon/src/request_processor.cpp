#include "devmgr/daemon/request_processor.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <utility>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "devmgr/daemon/atomic_file.hpp"
#include "devmgr/daemon/entry_json.hpp"
#include "devmgr/daemon/request_validation.hpp"
#include "devmgr/daemon/sysfs_device_probe.hpp"
#include "devmgr/pal/refusing_backends.hpp"
#include "devmgr/platform/linux/udev_field_mapping.hpp"
#include "devmgr/services/critical_device_guard.hpp"
#include "devmgr/services/device_key.hpp"

namespace devmgr::daemon {
namespace fs = std::filesystem;

namespace {
std::int64_t nowUtc() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

core::Result<void> validateEntryUtf8(const core::DisabledDeviceEntry& entry,
                                     const std::string& canonical) {
    try {
        (void)entryToJson(entry).dump();
        return {};
    } catch (const nlohmann::json::type_error&) {
        const std::array<std::pair<const char*, const std::string*>, 6> fields = {
            {{"bus", &entry.key.bus},
             {"vendor_id", &entry.key.vendorId},
             {"product_id", &entry.key.productId},
             {"serial", &entry.key.serial},
             {"position", &entry.key.position},
             {"path", &entry.lastSysfsPath}}};
        for (const auto& [fieldName, value] : fields) {
            if (!isValidUtf8(*value)) {
                return core::makeError(core::Error::Code::Io,
                                       "device " + escapeForMessage(canonical) + " has a " +
                                           fieldName + " (" + escapeForMessage(*value) +
                                           ") that is not valid UTF-8; devmgr cannot record it");
            }
        }
        return core::makeError(core::Error::Code::Io,
                               "device " + escapeForMessage(canonical) +
                                   " has a field that is not valid UTF-8; devmgr cannot record it");
    }
}
}  // namespace

RequestProcessor::RequestProcessor(pal::IDeviceController& controller,
                                   pal::ICriticalityProber& prober, IAuthority& authority,
                                   pal::IDriverManager& drivers, pal::IDeviceEnumerator& enumerator,
                                   StateStore& store, SnapshotService& snapshots,
                                   std::mutex& applyMutex, std::string sysfsRoot,
                                   pal::IKernelLog* kernelLog)
    : controller_(controller),
      prober_(prober),
      authority_(authority),
      drivers_(drivers),
      enumerator_(enumerator),
      store_(store),
      snapshots_(snapshots),
      applyMutex_(applyMutex),
      sysfsRoot_(std::move(sysfsRoot)),
      kernelLog_(kernelLog) {}

core::Result<void> RequestProcessor::snapshotBefore(const char* verb, const std::string& subject) {
    auto snap = snapshots_.create(core::SnapshotTrigger::Auto,
                                  core::SnapshotReason{.verb = verb, .subject = subject});
    if (!snap)
        return core::makeError(core::Error::Code::Io, std::string("snapshot before ") + verb +
                                                          " failed (" + snap.error().message +
                                                          "); mutation refused");
    return {};
}

core::Result<std::string> RequestProcessor::canonicalContained(const std::string& sysfsPath) const {
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(fs::path(sysfsPath), ec);
    if (ec) return core::makeError(core::Error::Code::NotFound, "cannot resolve " + sysfsPath);
    const fs::path root = fs::weakly_canonical(fs::path(sysfsRoot_), ec);
    const auto rel = canonical.lexically_relative(root);
    if (ec || rel.empty() || rel.native().starts_with(".."))
        return core::makeError(core::Error::Code::NotFound,
                               "path outside sysfs root: " + sysfsPath);
    if (!fs::is_directory(canonical, ec))
        return core::makeError(core::Error::Code::NotFound,
                               "device no longer present: " + sysfsPath);
    return canonical.string();
}

core::Result<std::string> RequestProcessor::canonicalLogDevicePath(
    const std::string& sysfsPath) const {
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(fs::path(sysfsPath), ec);
    if (ec || !fs::is_directory(canonical, ec)) {
        return core::makeError(core::Error::Code::NotFound,
                               "device no longer present: " + sysfsPath);
    }
    const fs::path sysRoot = fs::weakly_canonical(fs::path(sysfsRoot_), ec);
    if (ec) return core::makeError(core::Error::Code::NotFound, "cannot resolve sysfs root");

    // B3 strict containment: strictly under <sysfs>/devices (not <sysfs>/devices itself).
    const fs::path devicesRoot = sysRoot / "devices";
    const fs::path rel = canonical.lexically_relative(devicesRoot);
    if (rel.empty() || rel == "." || rel.native().starts_with("..")) {
        return core::makeError(core::Error::Code::NotFound,
                               "path not under sysfs devices tree: " + sysfsPath);
    }
    // Reject anything under <sysfs>/devices/virtual/.
    const auto firstSegment = *rel.begin();
    if (firstSegment == "virtual") {
        return core::makeError(core::Error::Code::NotFound,
                               "virtual sysfs device not eligible for kernel log: " + sysfsPath);
    }

    // Require `subsystem` symlink to resolve strictly to <sysfs>/bus/<allowlisted>.
    const fs::path subsysLink = canonical / "subsystem";
    if (!fs::is_symlink(subsysLink, ec)) {
        return core::makeError(core::Error::Code::NotFound,
                               "device has no subsystem link: " + sysfsPath);
    }
    const fs::path subsysTarget = fs::weakly_canonical(subsysLink, ec);
    if (ec) {
        return core::makeError(core::Error::Code::NotFound,
                               "unresolvable subsystem link: " + sysfsPath);
    }
    const fs::path busRoot = sysRoot / "bus";
    const fs::path busRel = subsysTarget.lexically_relative(busRoot);
    // Must be a single path component directly under <sysfs>/bus/<name>.
    if (busRel.empty() || busRel == "." || busRel.native().starts_with("..") ||
        busRel.has_parent_path()) {
        return core::makeError(core::Error::Code::NotFound,
                               "device subsystem is not a bus: " + sysfsPath);
    }
    const std::string busName = busRel.string();
    const bool allowlisted = std::ranges::any_of(platform_linux::kSubsystems,
                                                 [&](std::string_view s) { return s == busName; });
    if (!allowlisted) {
        return core::makeError(core::Error::Code::NotFound,
                               "device bus not allowlisted for kernel log: " + busName);
    }
    return canonical.string();
}

core::Result<void> RequestProcessor::ensureStateHealthy() const {
    if (store_.isDegraded()) return tl::unexpected(store_.degradedError());
    return {};
}

core::Result<void> RequestProcessor::authorize(const CallerId& caller, const char* action,
                                               bool interactive) {
    auto authorized = authority_.checkAuthorized(caller, action, interactive);
    if (!authorized) return tl::unexpected(authorized.error());
    if (!*authorized) return core::makeError(core::Error::Code::Permission, "authorization denied");
    return {};
}

core::Result<void> RequestProcessor::applyDisable(const std::string& canonical) {
    // Key building needs the enumerated Device (vendor/product/serial +
    // cloned-serial downgrade against the present set, spec §5.1). Enumerate
    // failure is tolerated as an empty set, and a device the enumerator
    // misses entirely still gets a key built straight from sysfs attributes
    // (Phase 5 Task 9 Step 1, pulled forward for T7 fix round 1).
    auto allResult = enumerator_.enumerate();
    const std::vector<core::Device> all = allResult ? *allResult : std::vector<core::Device>{};
    const auto device =
        std::ranges::find_if(all, [&](const core::Device& d) { return d.nativeId == canonical; });
    core::DisabledDeviceEntry entry;
    if (device != all.end()) {
        entry.key = services::makeDeviceKey(*device, all);
    } else {
        entry.key = services::makeDeviceKey(deviceFromSysfs(canonical));
    }
    entry.lastSysfsPath = canonical;
    entry.disabledAtUtc = nowUtc();
    // Q5: serialize identity fields before calling the controller so non-UTF-8
    // device strings are refused before any hardware change.
    if (auto valid = validateEntryUtf8(entry, canonical); !valid) return valid;

    auto applied = controller_.setEnabled(canonical, false, "");
    if (!applied) return tl::unexpected(applied.error());
    entry.mechanism = applied->has_value() ? "unbind" : "authorized";
    entry.lastDriver = applied->value_or("");

    const WriteOutcome saved = store_.upsert(entry);
    if (saved.kind == WriteOutcome::Kind::Durable) return {};
    if (saved.kind == WriteOutcome::Kind::WrittenNotDurable) {
        return core::makeError(core::Error::Code::Io,
                               "device disabled and recorded, but state.json durability is not "
                               "confirmed (" +
                                   saved.error.message + ")");
    }
    // B1: record was not written; re-enable the device so hardware and disk stay aligned.
    auto reEnabled = controller_.setEnabled(canonical, true, entry.lastDriver);
    if (reEnabled) {
        return core::makeError(
            core::Error::Code::Io,
            "could not save state.json (" + saved.error.message + "); device re-enabled");
    }
    return core::makeError(core::Error::Code::Io,
                           "could not save state.json (" + saved.error.message +
                               ") and re-enabling failed (" + reEnabled.error().message +
                               "); the device is disabled and not recorded");
}

core::Result<void> RequestProcessor::applyEnable(const std::string& canonical) {
    // Enable: touch hardware FIRST, keeping the record if the controller fails
    // (B11). If the hardware enable succeeds and removing the record is not
    // written, leave the device enabled and warn the caller (Q2) rather than
    // re-disabling hardware on a full/read-only disk. Match by lastSysfsPath
    // OR device key (Phase 5 review F-3).
    std::error_code dirEc;
    const bool probable = fs::is_directory(canonical, dirEc);
    const core::Device probed = probable ? deviceFromSysfs(canonical) : core::Device{};
    std::optional<core::DeviceKey> matchedKey;
    std::string hint;
    for (const auto& e : store_.entries()) {
        const bool pathMatch = e.lastSysfsPath == canonical;
        const bool keyMatch = probable && services::matchesDevice(e.key, probed);
        if (pathMatch || keyMatch) {
            matchedKey = e.key;
            hint = e.lastDriver;
            break;
        }
    }
    auto applied = controller_.setEnabled(canonical, true, hint);
    if (!applied) return tl::unexpected(applied.error());
    if (!matchedKey) return {};

    const WriteOutcome removed = store_.remove(*matchedKey);
    if (removed.kind == WriteOutcome::Kind::Durable) return {};
    if (removed.kind == WriteOutcome::Kind::WrittenNotDurable) {
        return core::makeError(core::Error::Code::Io,
                               "device enabled and its record removed, but state.json durability "
                               "is not confirmed (" +
                                   removed.error.message + ")");
    }
    const std::string msg = "device enabled, but state.json could not be updated (" +
                            removed.error.message +
                            "); devmgr will disable it again on the next hotplug or restart "
                            "unless you retry the enable after fixing the disk";
    spdlog::warn("{}", msg);
    return core::makeError(core::Error::Code::Io, msg);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<void> RequestProcessor::setDeviceEnabled(const CallerId& caller,
                                                      const std::string& sysfsPath, bool enabled) {
    if (auto v = validation::caller(caller); !v) return v;
    if (auto v = validation::sysfsPath(sysfsPath); !v) return v;
    auto canonical = canonicalContained(sysfsPath);
    if (!canonical) return tl::unexpected(canonical.error());
    if (auto ok = ensureStateHealthy(); !ok) return ok;

    if (!enabled) {
        auto facts = prober_.probe();
        if (!facts) return tl::unexpected(facts.error());
        const auto verdict = services::evaluateDisable(*facts, *canonical);
        if (!verdict.allowed) return core::makeError(core::Error::Code::Conflict, verdict.reason);
    }
    if (auto auth = authorize(caller, kActionSetDeviceEnabled); !auth) return auth;

    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    // Re-resolve and re-check the criticality guard under the apply mutex
    // after authorization to close the hotplug/mount TOCTOU window while
    // waiting on Polkit.
    canonical = canonicalContained(sysfsPath);
    if (!canonical) return tl::unexpected(canonical.error());
    if (!enabled) {
        auto facts = prober_.probe();
        if (!facts) return tl::unexpected(facts.error());
        const auto verdict = services::evaluateDisable(*facts, *canonical);
        if (!verdict.allowed) return core::makeError(core::Error::Code::Conflict, verdict.reason);
    }
    if (auto snap = snapshotBefore("SetDeviceEnabled", *canonical); !snap) return snap;
    return enabled ? applyEnable(*canonical) : applyDisable(*canonical);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<void> RequestProcessor::loadModule(const CallerId& caller, const std::string& name) {
    if (auto v = validation::caller(caller); !v) return v;
    if (auto v = validation::name(name, "module"); !v) return v;
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto auth = authorize(caller, kActionManageModules); !auth) return auth;
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto snap = snapshotBefore("LoadModule", name); !snap) return snap;
    return drivers_.loadModule(name);
}

// Guard (spec §6.3): holders/refcount + criticality of the devices bound to
// the module. Split out of unloadModule so the verb body stays validate →
// guard → authorize → act at a glance.
core::Result<void> RequestProcessor::guardModuleUnload(const std::string& name) {
    services::ModuleUnloadFacts moduleFacts;
    auto loaded = drivers_.listLoadedModules();
    if (!loaded) return tl::unexpected(loaded.error());
    const auto mod =
        std::ranges::find_if(*loaded, [&](const core::LoadedModule& m) { return m.name == name; });
    if (mod == loaded->end())
        return core::makeError(core::Error::Code::NotFound, "module '" + name + "' not loaded");
    moduleFacts.holders = mod->holders;
    moduleFacts.refCount = mod->refCount;
    auto affected = drivers_.devicesUsingModule(name);
    if (!affected) return tl::unexpected(affected.error());
    moduleFacts.affectedDevicePaths = *affected;
    auto facts = prober_.probe();
    if (!facts) return tl::unexpected(facts.error());
    const auto verdict = services::evaluateModuleUnload(*facts, moduleFacts);
    if (!verdict.allowed) return core::makeError(core::Error::Code::Conflict, verdict.reason);
    return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<void> RequestProcessor::unloadModule(const CallerId& caller, const std::string& name) {
    if (auto v = validation::caller(caller); !v) return v;
    if (auto v = validation::name(name, "module"); !v) return v;
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto guarded = guardModuleUnload(name); !guarded) return guarded;
    if (auto auth = authorize(caller, kActionManageModules); !auth) return auth;
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto guarded = guardModuleUnload(name); !guarded) return guarded;
    if (auto snap = snapshotBefore("UnloadModule", name); !snap) return snap;
    return drivers_.unloadModule(name);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<void> RequestProcessor::bindDriver(const CallerId& caller,
                                                const std::string& sysfsPath,
                                                const std::string& driverName) {
    if (auto v = validation::caller(caller); !v) return v;
    if (auto v = validation::sysfsPath(sysfsPath); !v) return v;
    if (auto v = validation::name(driverName, "driver"); !v) return v;
    auto canonical = canonicalContained(sysfsPath);
    if (!canonical) return tl::unexpected(canonical.error());
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto auth = authorize(caller, kActionManageDrivers); !auth) return auth;
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto snap = snapshotBefore("BindDriver", *canonical); !snap) return snap;
    return controller_.bindDriver(*canonical, driverName);  // surgical: no store
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<void> RequestProcessor::unbindDriver(const CallerId& caller,
                                                  const std::string& sysfsPath) {
    if (auto v = validation::caller(caller); !v) return v;
    if (auto v = validation::sysfsPath(sysfsPath); !v) return v;
    auto canonical = canonicalContained(sysfsPath);
    if (!canonical) return tl::unexpected(canonical.error());
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    auto facts = prober_.probe();  // unbind ≡ disable risk (spec §6.1)
    if (!facts) return tl::unexpected(facts.error());
    const auto verdict = services::evaluateDisable(*facts, *canonical);
    if (!verdict.allowed) return core::makeError(core::Error::Code::Conflict, verdict.reason);
    if (auto auth = authorize(caller, kActionManageDrivers); !auth) return auth;
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    canonical = canonicalContained(sysfsPath);
    if (!canonical) return tl::unexpected(canonical.error());
    {
        auto recheckFacts = prober_.probe();
        if (!recheckFacts) return tl::unexpected(recheckFacts.error());
        const auto recheckVerdict = services::evaluateDisable(*recheckFacts, *canonical);
        if (!recheckVerdict.allowed)
            return core::makeError(core::Error::Code::Conflict, recheckVerdict.reason);
    }
    if (auto snap = snapshotBefore("UnbindDriver", *canonical); !snap) return snap;
    return controller_.unbindDriver(*canonical);  // surgical: no store
}

core::Result<std::vector<core::DisabledDeviceEntry>> RequestProcessor::listDisabledDevices() const {
    if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
    return store_.entries();
}

core::Result<std::vector<core::SnapshotMeta>> RequestProcessor::snapshotList() {
    return snapshots_.list();  // unprivileged: metadata only, no secrets
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — two snapshot ids
core::Result<core::SnapshotDiff> RequestProcessor::snapshotDiff(const std::string& baseId,
                                                                const std::string& targetId) {
    if (auto v = validation::snapshotId(baseId); !v) return tl::unexpected(v.error());
    // Empty target is the documented "diff against live state" form; anything
    // else must be a well-formed id.
    if (!targetId.empty())
        if (auto v = validation::snapshotId(targetId); !v) return tl::unexpected(v.error());
    // The live capture must not interleave with a mutating verb and depends on
    // StateStore::entries(); a stored-vs-stored diff reads only the snapshot
    // store and remains available while state.json is degraded.
    if (targetId.empty()) {
        if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
        const std::scoped_lock lock(applyMutex_);
        if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
        return snapshots_.diff(baseId, targetId);
    }
    return snapshots_.diff(baseId, targetId);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<std::string> RequestProcessor::snapshotCreate(const CallerId& caller,
                                                           const std::string& label) {
    if (auto v = validation::caller(caller); !v) return tl::unexpected(v.error());
    if (auto v = validation::snapshotLabel(label); !v) return tl::unexpected(v.error());
    if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
    if (auto auth = authorize(caller, kActionManageSnapshots); !auth)
        return tl::unexpected(auth.error());
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
    return snapshots_.create(core::SnapshotTrigger::Manual,
                             core::SnapshotReason{.verb = "", .subject = label});
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<core::RestoreOutcome> RequestProcessor::snapshotRestore(const CallerId& caller,
                                                                     const std::string& id) {
    if (auto v = validation::caller(caller); !v) return tl::unexpected(v.error());
    if (auto v = validation::snapshotId(id); !v) return tl::unexpected(v.error());
    if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
    if (auto auth = authorize(caller, kActionManageSnapshots); !auth)
        return tl::unexpected(auth.error());
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return tl::unexpected(ok.error());
    return snapshots_.restore(id);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<void> RequestProcessor::snapshotDelete(const CallerId& caller, const std::string& id) {
    if (auto v = validation::caller(caller); !v) return v;
    if (auto v = validation::snapshotId(id); !v) return v;
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    if (auto auth = authorize(caller, kActionManageSnapshots); !auth) return auth;
    const std::scoped_lock lock(applyMutex_);
    if (auto ok = ensureStateHealthy(); !ok) return ok;
    return snapshots_.remove(id);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — CallerId aliases std::string
core::Result<core::KernelLogReply> RequestProcessor::readDeviceLogs(
    const CallerId& caller, const std::string& sysfsPath, const core::KernelLogQuery& query,
    bool interactive) {
    if (auto v = validation::caller(caller); !v) return tl::unexpected(v.error());
    if (auto v = validation::sysfsPath(sysfsPath); !v) return tl::unexpected(v.error());
    if (query.limit == 0U) {
        return core::makeError(core::Error::Code::InvalidArgs, "limit must be between 1 and 1000");
    }
    auto canonical = canonicalLogDevicePath(sysfsPath);
    if (!canonical) return tl::unexpected(canonical.error());
    if (auto auth = authorize(caller, kActionReadKernelLog, interactive); !auth) {
        return tl::unexpected(auth.error());
    }
    pal::IKernelLog& reader = kernelLog_ != nullptr ? *kernelLog_ : pal::refusingKernelLog();
    return reader.readDeviceLogs(*canonical, query);
}

}  // namespace devmgr::daemon
