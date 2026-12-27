#include "devmgr/app/application_facade.hpp"

#include <atomic>
#include <set>
#include <utility>

#include "devmgr/app/disabled_overlay.hpp"
#include "devmgr/core/events.hpp"
#include "devmgr/core/snapshot_presentation.hpp"

namespace devmgr::app {

namespace {

// Releases the serialization gate on EVERY worker exit path (spec §5.4).
struct InstallActiveGuard {
    std::atomic<bool>& flag;
    explicit InstallActiveGuard(std::atomic<bool>& f) : flag(f) {}
    InstallActiveGuard(const InstallActiveGuard&) = delete;
    InstallActiveGuard& operator=(const InstallActiveGuard&) = delete;
    InstallActiveGuard(InstallActiveGuard&&) = delete;
    InstallActiveGuard& operator=(InstallActiveGuard&&) = delete;
    ~InstallActiveGuard() { flag.store(false); }
};
}  // namespace

std::future<void> ApplicationFacade::refresh() {
    return scheduler_.submit([this] {
        auto result = enumerator_.enumerate();
        if (!result) {
            bus_.publish(
                core::ErrorEvent{.source = "enumerate", .message = result.error().message});
            return;
        }
        if (channel_ != nullptr) {
            // ONE bulk fetch per refresh (spec §6.1). The device rows themselves
            // come from sysfs and are unaffected by the daemon, so a failed
            // overlay fetch still renders every device — but it is no longer
            // SILENT: this is an unprivileged read, so its outcome is exactly
            // the evidence devmgrd's availability note is made of, and it is the
            // point that re-observes reachability while the user sits on the
            // Devices tab. Partial failure, named (docs/DESIGN.md §6): the rows
            // are valid prior data, the disabled overlay is what could not be
            // refreshed.
            auto disabled = channel_->listDisabledDevices();
            if (disabled) {
                applyDisabledOverlay(*result, *disabled);
                observeDaemonRead(std::nullopt, /*fromDisabledList=*/true);
            } else {
                observeDaemonRead(disabled.error(), /*fromDisabledList=*/true);
                bus_.publish(core::ErrorEvent{
                    .source = "disabled-overlay",
                    .message = "Could not refresh devices; showing the previous result."});
            }
        }
        service_.applyEnumeration(std::move(*result));
    });
}

std::future<void> ApplicationFacade::setDeviceEnabled(const core::DeviceId& id, bool enabled) {
    return scheduler_.submit([this, id, enabled] {
        const std::string taskId = "set-enabled:" + id.value;
        const auto device = service_.findById(id);  // resolve at execution time
        if (!device) {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = taskId, .ok = false, .message = "device no longer present"});
            return;
        }
        if (channel_ == nullptr) {
            bus_.publish(
                core::TaskCompletedEvent{.taskId = taskId,
                                         .ok = false,
                                         .message = "built without privileged-helper support"});
            return;
        }
        auto result = channel_->setDeviceEnabled(*device, enabled);
        if (result) {
            observeDaemonReachable();
            bus_.publish(core::TaskCompletedEvent{
                .taskId = taskId,
                .ok = true,
                .message = (enabled ? "Enabled " : "Disabled ") + device->name});
        } else {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = taskId, .ok = false, .message = result.error().message});
        }
    });
}

services::GuardVerdict ApplicationFacade::canDisable(const core::DeviceId& id) const {
    if (prober_ == nullptr) return {};
    const auto device = service_.findById(id);
    if (!device) return {};
    auto facts = prober_->probe();
    if (!facts) return {};  // advisory unavailable → allowed; daemon is authoritative
    return services::evaluateDisable(*facts, device->nativeId);
}

std::optional<pal::CriticalityFacts> ApplicationFacade::criticalityFacts() const {
    if (prober_ == nullptr) return std::nullopt;
    auto facts = prober_->probe();
    if (!facts) return std::nullopt;
    return *facts;
}

std::vector<core::Driver> ApplicationFacade::driverInfo(const core::DeviceId& id) const {
    if (drivers_ == nullptr) return {};
    const auto device = service_.findById(id);
    if (!device) return {};
    auto result = drivers_->driversFor(*device);
    return result ? *result : std::vector<core::Driver>{};
}

core::Result<std::vector<core::LoadedModule>> ApplicationFacade::listModules() const {
    if (drivers_ == nullptr)
        return core::makeError(core::Error::Code::Unsupported, "built without kmod support");
    return drivers_->listLoadedModules();
}

core::Result<core::Driver> ApplicationFacade::moduleDetail(const std::string& name) const {
    if (drivers_ == nullptr)
        return core::makeError(core::Error::Code::Unsupported, "built without kmod support");
    return drivers_->moduleInfo(name);
}

core::Result<core::ModprobeInfo> ApplicationFacade::modprobeDetail(const std::string& name) const {
    if (drivers_ == nullptr)
        return core::makeError(core::Error::Code::Unsupported, "built without kmod support");
    return drivers_->modprobeInfo(name);
}

std::optional<pal::ISystemInfo::Info> ApplicationFacade::systemInfo() const {
    if (systemInfo_ == nullptr) return std::nullopt;
    auto info = systemInfo_->query();
    if (!info) return std::nullopt;
    return *info;
}

services::GuardVerdict ApplicationFacade::canUnloadModule(const std::string& name) const {
    if (drivers_ == nullptr || prober_ == nullptr) return {};  // advisory unavailable
    services::ModuleUnloadFacts moduleFacts;
    auto loaded = drivers_->listLoadedModules();
    if (!loaded) return {};
    for (const auto& m : *loaded) {
        if (m.name != name) continue;
        moduleFacts.holders = m.holders;
        moduleFacts.refCount = m.refCount;
    }
    if (auto affected = drivers_->devicesUsingModule(name); affected)
        moduleFacts.affectedDevicePaths = *affected;
    auto facts = prober_->probe();
    if (!facts) return {};
    return services::evaluateModuleUnload(*facts, moduleFacts);
}

std::future<void> ApplicationFacade::runChannelTask(
    std::string taskId, std::string okMessage, bool modulesChanged,
    std::function<core::Result<void>(pal::IPrivilegedChannel&)> call) {
    return scheduler_.submit([this, taskId = std::move(taskId), okMessage = std::move(okMessage),
                              modulesChanged, call = std::move(call)] {
        if (channel_ == nullptr) {
            bus_.publish(
                core::TaskCompletedEvent{.taskId = taskId,
                                         .ok = false,
                                         .message = "built without privileged-helper support"});
            return;
        }
        auto result = call(*channel_);
        if (result) {
            observeDaemonReachable();
            bus_.publish(
                core::TaskCompletedEvent{.taskId = taskId, .ok = true, .message = okMessage});
            if (modulesChanged) bus_.publish(core::ModulesChangedEvent{});
        } else {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = taskId, .ok = false, .message = result.error().message});
        }
    });
}

std::future<void> ApplicationFacade::loadModule(const std::string& name) {
    return runChannelTask("load-module:" + name, "Loaded module " + name, true,
                          [name](pal::IPrivilegedChannel& c) { return c.loadModule(name); });
}

std::future<void> ApplicationFacade::unloadModule(const std::string& name) {
    return runChannelTask("unload-module:" + name, "Unloaded module " + name, true,
                          [name](pal::IPrivilegedChannel& c) { return c.unloadModule(name); });
}

std::future<void> ApplicationFacade::bindDriver(const core::DeviceId& id,
                                                const std::string& driverName) {
    const auto device = service_.findById(id);
    if (!device) {
        return runChannelTask("bind-driver:" + id.value, "", false,
                              [](pal::IPrivilegedChannel&) -> core::Result<void> {
                                  return core::makeError(core::Error::Code::NotFound,
                                                         "device no longer present");
                              });
    }
    return runChannelTask("bind-driver:" + id.value, "Bound " + driverName + " to " + device->name,
                          false, [device = *device, driverName](pal::IPrivilegedChannel& c) {
                              return c.bindDriver(device, driverName);
                          });
}

std::future<void> ApplicationFacade::unbindDriver(const core::DeviceId& id) {
    const auto device = service_.findById(id);
    if (!device) {
        return runChannelTask("unbind-driver:" + id.value, "", false,
                              [](pal::IPrivilegedChannel&) -> core::Result<void> {
                                  return core::makeError(core::Error::Code::NotFound,
                                                         "device no longer present");
                              });
    }
    return runChannelTask(
        "unbind-driver:" + id.value, "Unbound driver from " + device->name, false,
        [device = *device](pal::IPrivilegedChannel& c) { return c.unbindDriver(device); });
}

// ---- Phase 6: firmware/driver updates ----

core::UpdateProviderState ApplicationFacade::buildProviderState(pal::IUpdateProvider& provider) {
    core::UpdateProviderState st;
    st.providerId = provider.providerId();
    st.availability = provider.availability();
    if (!st.availability.available) {
        st.candidates = lastGoodCandidates(st.providerId);
        return st;
    }
    if (auto candidates = provider.enumerate()) {
        st.candidates = std::move(*candidates);
    } else {
        st.refreshError = candidates.error();
        st.candidates = lastGoodCandidates(st.providerId);  // §8.1 deliberate retain
    }
    reconcilePending(provider, st.providerId, !st.refreshError.has_value());
    return st;
}

void ApplicationFacade::reconcilePending(pal::IUpdateProvider& provider,
                                         const std::string& providerId, bool enumerateSucceeded) {
    // M1 reconcile (§8.2): the provider's durable history (fwupd
    // GetHistory/GetResults) is authoritative. Upsert every reported action,
    // then clear an entry ONLY on positive evidence — the pending query
    // succeeded, enumerate succeeded, AND the key is absent from the report. A
    // failed pending query or a failed enumerate is NO evidence, so the sticky
    // entry is retained. Never derived from the candidate list (V4).
    auto pending = provider.pendingActions();
    if (!pending) return;
    std::set<std::pair<std::string, std::string>> reported;
    for (const auto& action : *pending) {
        // Key under the reconciling provider's id so the positive-evidence
        // clear (erasePendingNotIn, same id) can always reach these entries —
        // defense-in-depth against a provider reporting a foreign providerId.
        core::PendingAction owned = action;
        owned.providerId = providerId;
        reported.insert({owned.providerId, owned.deviceId});
        upsertPending(owned);
    }
    if (enumerateSucceeded) erasePendingNotIn(providerId, reported);
}

std::future<void> ApplicationFacade::refreshUpdates() {
    return scheduler_.submit([this] {
        std::vector<core::UpdateProviderState> next;
        next.reserve(updateProviders_.size());
        for (auto* provider : updateProviders_) next.push_back(buildProviderState(*provider));
        {
            std::scoped_lock lock(updatesMutex_);
            updatesSnapshot_ = std::move(next);
        }
        bus_.publish(core::UpdatesRefreshedEvent{});
    });
}

std::future<void> ApplicationFacade::installUpdate(std::string providerId, std::string candidateId,
                                                   core::ReleaseRef release) {
    const std::string taskId = "install-update:" + candidateId;
    // Serialize in-process (spec §5.4): claim the slot synchronously, before
    // scheduling, so a racing second caller observes it taken and the provider
    // never sees a concurrent install.
    if (installActive_.exchange(true)) {
        bus_.publish(core::TaskCompletedEvent{
            .taskId = taskId, .ok = false, .message = "another update is already in progress"});
        std::promise<void> done;
        done.set_value();
        return done.get_future();
    }
    try {
        return scheduler_.submit([this, providerId = std::move(providerId),
                                  candidateId = std::move(candidateId),
                                  release = std::move(release), taskId] {
            InstallActiveGuard guard{installActive_};  // release the slot on every exit
            auto* provider = findProvider(providerId);
            if (provider == nullptr) {
                bus_.publish(core::TaskCompletedEvent{
                    .taskId = taskId,
                    .ok = false,
                    .message = "update provider not found: " + providerId});
                return;
            }
            // V1 defense-in-depth: refuse a status-only provider even though the UI
            // pre-gates the install verb.
            if (!pal::hasCap(provider->capabilities(), pal::UpdateProviderCaps::Install)) {
                bus_.publish(
                    core::TaskCompletedEvent{.taskId = taskId,
                                             .ok = false,
                                             .message = "provider is status-only: " + providerId});
                return;
            }
            auto outcome = provider->install(
                candidateId, release, [this, taskId](const runtime::ProgressUpdate& update) {
                    bus_.publish(core::TaskProgressEvent{
                        .taskId = taskId, .percent = update.percent, .stage = update.stage});
                });
            if (outcome) {
                if (outcome->disposition != core::InstallDisposition::Completed) {
                    // Seed the durable record immediately (§8.2 (a)); the next
                    // refresh reconciles it against provider history. deviceName is
                    // the candidate id here — provider-reported entries carry the
                    // human name; this session seed keys and surfaces by id.
                    upsertPending(
                        core::PendingAction{.providerId = providerId,
                                            .deviceId = candidateId,
                                            .deviceName = candidateId,
                                            .disposition = outcome->disposition,
                                            .version = outcome->observedVersion.value_or("")});
                }
                bus_.publish(core::TaskCompletedEvent{
                    .taskId = taskId, .ok = true, .message = outcome->message});
            } else {
                bus_.publish(core::TaskCompletedEvent{
                    .taskId = taskId, .ok = false, .message = outcome.error().message});
            }
            bus_.publish(core::UpdatesChangedEvent{});
        });
    } catch (...) {
        installActive_.store(false);  // scheduler stopping: release the slot we claimed
        throw;
    }
}

// ---- Phase 7: snapshots ----

std::future<void> ApplicationFacade::refreshSnapshots() {
    return scheduler_.submit([this] {
        if (channel_ == nullptr) {
            // Read degradation: no channel, no snapshots — publish so VMs
            // still rebuild to the empty state.
            {
                std::scoped_lock lock(snapshotsMutex_);
                snapshots_.clear();
            }
            bus_.publish(core::SnapshotsRefreshedEvent{});
            return;
        }
        auto result = channel_->snapshotList();
        if (!result) {
            observeDaemonRead(result.error(), /*fromDisabledList=*/false);
            bus_.publish(
                core::ErrorEvent{.source = "snapshot-list", .message = result.error().message});
            // The list stays intact, mirroring refresh() — but the refreshed
            // event still fires so views re-read availability and render the
            // degraded note. Without it the note would wait for an unrelated
            // event, and the view would keep asserting a healthy empty store.
            bus_.publish(core::SnapshotsRefreshedEvent{});
            return;
        }
        {
            std::scoped_lock lock(snapshotsMutex_);
            snapshots_ = std::move(*result);
        }
        observeDaemonRead(std::nullopt, /*fromDisabledList=*/false);
        bus_.publish(core::SnapshotsRefreshedEvent{});
    });
}

std::vector<core::SnapshotMeta> ApplicationFacade::snapshots() const {
    std::scoped_lock lock(snapshotsMutex_);
    return snapshots_;
}

std::optional<core::Error> ApplicationFacade::daemonAvailability() const {
    std::scoped_lock lock(snapshotsMutex_);
    if (daemonUnreachableError_) return daemonUnreachableError_;
    return daemonDegradedError_;
}

void ApplicationFacade::observeDaemonRead(const std::optional<core::Error>& error,
                                          bool fromDisabledList) {
    std::optional<core::Error> degradedToKeep;
    bool reportDegraded = false;
    {
        std::scoped_lock lock(snapshotsMutex_);
        if (!error) {
            daemonUnreachableError_.reset();
            if (fromDisabledList) daemonDegradedError_.reset();
            degradedToKeep = daemonDegradedError_;
        } else if (fromDisabledList && error->code == core::Error::Code::Io &&
                   !core::isDaemonUnreachableError(*error)) {
            daemonUnreachableError_.reset();
            daemonDegradedError_ = error;
            reportDegraded = true;
        } else {
            daemonUnreachableError_ = error;
            if (core::isDaemonUnreachableError(*error)) daemonDegradedError_.reset();
        }
    }
    // Single write point for devmgrd's availability: BackendStatusVM logs the
    // raw diagnostic once per transition, so every view watching the note costs
    // zero extra log lines.
    if (!error) {
        if (degradedToKeep) {
            backendStatus_.observe(core::BackendId::Devmgrd, core::UnavailabilityKind::Degraded,
                                   degradedToKeep->message);
        } else {
            backendStatus_.observe(core::BackendId::Devmgrd, std::nullopt);
        }
    } else if (reportDegraded) {
        backendStatus_.observe(core::BackendId::Devmgrd, core::UnavailabilityKind::Degraded,
                               error->message);
    } else {
        backendStatus_.observe(core::BackendId::Devmgrd, error);
    }
}

void ApplicationFacade::observeDaemonReachable() {
    // A mutating call that succeeded proves the daemon answered and its state
    // store is healthy (degraded mode refuses all mutations).
    if (daemonAvailability()) observeDaemonRead(std::nullopt, /*fromDisabledList=*/true);
}

std::future<void> ApplicationFacade::refreshSnapshotDiff(std::string baseId, std::string targetId) {
    return scheduler_.submit([this, baseId = std::move(baseId), targetId = std::move(targetId)] {
        if (channel_ == nullptr) {
            // Read degradation, same shape as refreshSnapshots(): clear and
            // publish so the view leaves its loading state.
            {
                std::scoped_lock lock(snapshotsMutex_);
                diff_.reset();
            }
            bus_.publish(core::SnapshotDiffRefreshedEvent{});
            return;
        }
        auto result = channel_->snapshotDiff(baseId, targetId);
        if (!result) {
            // Unlike the list, a failed diff clears the cache: a preview that
            // silently showed the previous pair's diff would misdescribe what
            // a restore is about to do.
            {
                std::scoped_lock lock(snapshotsMutex_);
                diff_.reset();
            }
            bus_.publish(
                core::ErrorEvent{.source = "snapshot-diff", .message = result.error().message});
            bus_.publish(core::SnapshotDiffRefreshedEvent{});
            return;
        }
        {
            std::scoped_lock lock(snapshotsMutex_);
            diff_ = std::move(*result);
        }
        bus_.publish(core::SnapshotDiffRefreshedEvent{});
    });
}

std::optional<core::SnapshotDiff> ApplicationFacade::snapshotDiff() const {
    std::scoped_lock lock(snapshotsMutex_);
    return diff_;
}

std::optional<core::RestoreOutcome> ApplicationFacade::lastRestoreOutcome() const {
    std::scoped_lock lock(snapshotsMutex_);
    return lastRestore_;
}

std::future<void> ApplicationFacade::runSnapshotMutation(
    std::string taskId, std::function<core::Result<std::string>(pal::IPrivilegedChannel&)> call) {
    return scheduler_.submit([this, taskId = std::move(taskId), call = std::move(call)] {
        if (channel_ == nullptr) {
            bus_.publish(
                core::TaskCompletedEvent{.taskId = taskId,
                                         .ok = false,
                                         .message = "built without privileged-helper support"});
            return;
        }
        auto result = call(*channel_);
        if (result) {
            observeDaemonReachable();
            bus_.publish(
                core::TaskCompletedEvent{.taskId = taskId, .ok = true, .message = *result});
            bus_.publish(core::SnapshotsChangedEvent{});
        } else {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = taskId, .ok = false, .message = result.error().message});
        }
    });
}

std::future<void> ApplicationFacade::createSnapshot(std::string label) {
    std::string taskId = "snapshot-create:" + label;
    return runSnapshotMutation(
        std::move(taskId),
        [label = std::move(label)](pal::IPrivilegedChannel& c) -> core::Result<std::string> {
            auto id = c.snapshotCreate(label);
            if (!id) return tl::unexpected(id.error());
            return "Created snapshot " + core::snapshotShortId(*id);
        });
}

std::future<void> ApplicationFacade::restoreSnapshot(std::string id) {
    std::string taskId = "snapshot-restore:" + id;
    return runSnapshotMutation(
        std::move(taskId),
        [this, id = std::move(id)](pal::IPrivilegedChannel& c) -> core::Result<std::string> {
            auto outcome = c.snapshotRestore(id);
            {
                // Retained for the UIs' recovery guidance. A failed restore
                // clears it: there is no outcome to compose guidance from, and
                // a stale one would name the wrong safety snapshot.
                std::scoped_lock lock(snapshotsMutex_);
                lastRestore_ = outcome ? std::optional{*outcome} : std::nullopt;
            }
            if (!outcome) return tl::unexpected(outcome.error());
            return core::restoreSummary(*outcome);
        });
}

std::future<void> ApplicationFacade::deleteSnapshot(std::string id) {
    std::string taskId = "snapshot-delete:" + id;
    return runSnapshotMutation(
        std::move(taskId),
        [id = std::move(id)](pal::IPrivilegedChannel& c) -> core::Result<std::string> {
            auto result = c.snapshotDelete(id);
            if (!result) return tl::unexpected(result.error());
            return "Deleted snapshot " + core::snapshotShortId(id);
        });
}

std::vector<core::UpdateProviderState> ApplicationFacade::updatesSnapshot() const {
    std::scoped_lock lock(updatesMutex_);
    return updatesSnapshot_;
}

std::vector<core::PendingAction> ApplicationFacade::pendingUpdateActions() const {
    std::scoped_lock lock(updatesMutex_);
    std::vector<core::PendingAction> actions;
    actions.reserve(pending_.size());
    for (const auto& [key, action] : pending_) actions.push_back(action);
    return actions;
}

bool ApplicationFacade::rebootPendingEffective() const {
    {
        std::scoped_lock lock(updatesMutex_);
        for (const auto& [key, action] : pending_)
            if (action.disposition == core::InstallDisposition::NeedsReboot) return true;
    }
    const auto info = systemInfo();  // outside the lock: may query the PAL
    return info.has_value() && info->rebootPending;
}

bool ApplicationFacade::installActive() const {
    return installActive_.load();
}

pal::IUpdateProvider* ApplicationFacade::findProvider(const std::string& providerId) const {
    for (auto* provider : updateProviders_)
        if (provider->providerId() == providerId) return provider;
    return nullptr;
}

std::vector<core::UpdateCandidate> ApplicationFacade::lastGoodCandidates(
    const std::string& providerId) const {
    std::scoped_lock lock(updatesMutex_);
    for (const auto& st : updatesSnapshot_)
        if (st.providerId == providerId) return st.candidates;
    return {};
}

void ApplicationFacade::upsertPending(const core::PendingAction& action) {
    std::scoped_lock lock(updatesMutex_);
    pending_[{action.providerId, action.deviceId}] = action;
}

void ApplicationFacade::erasePendingNotIn(
    const std::string& providerId, const std::set<std::pair<std::string, std::string>>& reported) {
    std::scoped_lock lock(updatesMutex_);
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->first.first == providerId && !reported.contains(it->first))
            it = pending_.erase(it);
        else
            ++it;
    }
}

core::Result<core::KernelLogReply> ApplicationFacade::readDeviceLogsSync(
    const core::DeviceId& id, const core::KernelLogQuery& query, bool interactive) {
    if (!capabilities_.kernelLog || kernelLog_ == nullptr) {
        return core::makeError(core::Error::Code::Unsupported,
                               "kernel logs are not supported on this platform");
    }
    const auto device = service_.findById(id);
    if (!device || device->nativeId.empty()) {
        return core::makeError(core::Error::Code::NotFound, "device not found: " + id.value);
    }

    auto direct = kernelLog_->readDeviceLogs(device->nativeId, query);
    if (direct || direct.error().code != core::Error::Code::Permission) {
        return direct;
    }

    // EPERM/EACCES on direct /dev/kmsg (dmesg_restrict=1): fall back to
    // devmgrd through the privileged channel with the caller's interactive flag.
    if (!capabilities_.privilegedChannel || channel_ == nullptr) {
        return direct;
    }
    auto viaDaemon = channel_->readDeviceLogs(device->nativeId, query, interactive);
    if (viaDaemon) observeDaemonReachable();
    return viaDaemon;
}

std::future<core::Result<core::KernelLogReply>> ApplicationFacade::deviceLog(
    const core::DeviceId& id, const core::KernelLogQuery& query, bool interactive) {
    return scheduler_.submit(
        [this, id, query, interactive] { return readDeviceLogsSync(id, query, interactive); });
}

}  // namespace devmgr::app
