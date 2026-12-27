#pragma once
#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "devmgr/app/backend_status_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/core/models.hpp"
#include "devmgr/core/snapshot_diff.hpp"
#include "devmgr/core/snapshot_models.hpp"
#include "devmgr/core/update_models.hpp"
#include "devmgr/pal/backend_set.hpp"
#include "devmgr/pal/capabilities.hpp"
#include "devmgr/pal/criticality.hpp"
#include "devmgr/pal/interfaces.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "devmgr/services/critical_device_guard.hpp"

namespace devmgr::app {

// The single command/read surface the frontends use. refresh() runs enumeration
// on the TaskScheduler so the UI thread never blocks on I/O.
class ApplicationFacade {
   public:
    // channel/prober/drivers/systemInfo are optional (null in D-Bus-free or
    // kmod-less builds): without a channel setDeviceEnabled reports
    // Unsupported; without a prober canDisable/canUnloadModule are
    // advisory-unavailable and answer "allowed" (devmgrd remains
    // authoritative); without drivers/systemInfo the read methods degrade to
    // {} / nullopt / Unsupported.
    ApplicationFacade(pal::IDeviceEnumerator& enumerator, runtime::TaskScheduler& scheduler,
                      runtime::EventBus& bus, DeviceService& service,
                      pal::IPrivilegedChannel* channel = nullptr,
                      pal::ICriticalityProber* prober = nullptr,
                      pal::IDriverManager* drivers = nullptr,
                      pal::ISystemInfo* systemInfo = nullptr,
                      std::vector<pal::IUpdateProvider*> updateProviders = {},
                      pal::IKernelLog* kernelLog = nullptr)
        : enumerator_(enumerator),
          scheduler_(scheduler),
          bus_(bus),
          service_(service),
          channel_(channel),
          prober_(prober),
          drivers_(drivers),
          systemInfo_(systemInfo),
          kernelLog_(kernelLog),
          updateProviders_(std::move(updateProviders)),
          // Derived, so capabilities() stays truthful for a directly-wired
          // facade. Hotplug and device control are not this facade's seams —
          // HotplugService owns the monitor and mutation goes through the
          // privileged channel — so they read as unimplemented here.
          capabilities_{.deviceEnumeration = true,
                        .hotplug = false,
                        .deviceControl = false,
                        .driverManagement = drivers_ != nullptr,
                        .privilegedChannel = channel_ != nullptr,
                        .updateProviders = !updateProviders_.empty(),
                        .criticalityProbing = prober_ != nullptr,
                        .systemInfo = systemInfo_ != nullptr,
                        .kernelLog = kernelLog_ != nullptr} {
        backendStatus_.applyCapabilities(capabilities_);
    }

    // The seam constructor: takes the whole platform backend set and the
    // platform's capability descriptor, so a composition root names no platform
    // type and holds no nullable backend. Every reference in the set is valid to
    // call — an interface the platform does not implement carries the refusing
    // implementation — so the degradation paths below are reached through
    // Unsupported results rather than through a null check.
    ApplicationFacade(const pal::BackendSet& backends, pal::PlatformCapabilities capabilities,
                      runtime::TaskScheduler& scheduler, runtime::EventBus& bus,
                      DeviceService& service)
        : enumerator_(backends.enumerator),
          scheduler_(scheduler),
          bus_(bus),
          service_(service),
          channel_(&backends.privileged),
          prober_(&backends.criticality),
          drivers_(&backends.drivers),
          systemInfo_(&backends.systemInfo),
          kernelLog_(&backends.kernelLog),
          updateProviders_(backends.updateProviders),
          capabilities_(capabilities) {
        // Resolved once, here: a backend whose capability the platform does not
        // implement is unsupported from this point on, so no view has to attempt
        // a call to discover it (backend-availability, "Unsupported verb is
        // absent rather than disabled").
        backendStatus_.applyCapabilities(capabilities_);
    }

    // What the running platform implements. Constant for the process: a
    // platform cannot grow a capability while running, so presentation code
    // applies this once rather than re-deriving it per frame.
    pal::PlatformCapabilities capabilities() const { return capabilities_; }

    // Runs enumeration on the TaskScheduler. The caller MUST wait on (or get)
    // the returned future before destroying this facade — the worker task
    // captures `this`, so discarding the future and destroying the facade would
    // dereference a dangling pointer.
    std::future<void> refresh();

    // Phase 4 mutation: resolves the device, calls the privileged channel on a
    // worker, publishes exactly ONE TaskCompletedEvent{taskId =
    // "set-enabled:" + id.value} — success and every failure mode alike.
    // Same future-custody contract as refresh(). The channel call may block
    // for ~minutes on interactive polkit auth; never wait on the UI thread.
    std::future<void> setDeviceEnabled(const core::DeviceId& id, bool enabled);

    // Advisory guard for UX (grey-out/annotate): pure core policy over
    // freshly probed facts. devmgrd re-checks authoritatively on every
    // request — this result is never a substitute for that.
    services::GuardVerdict canDisable(const core::DeviceId& id) const;

    // The probed facts behind canDisable(), for callers that must classify MANY
    // devices at once: canDisable() re-probes the filesystem per call, which a
    // per-row loop must never do. Probe once, then apply the pure policy
    // (services::evaluateDisable / core::classifyDevice) to every row.
    // nullopt when no prober is wired or the probe failed — callers degrade to
    // "unmarked", exactly as the advisory guard degrades to "allowed".
    std::optional<pal::CriticalityFacts> criticalityFacts() const;

    std::vector<core::Device> devices() const { return service_.devices(); }
    std::optional<core::Device> findById(const core::DeviceId& id) const {
        return service_.findById(id);
    }

    // Reads (sync; {} / advisory-allowed degradation when seams are null).
    std::vector<core::Driver> driverInfo(const core::DeviceId& id) const;
    core::Result<std::vector<core::LoadedModule>> listModules() const;
    core::Result<core::Driver> moduleDetail(const std::string& name) const;
    core::Result<core::ModprobeInfo> modprobeDetail(const std::string& name) const;
    std::optional<pal::ISystemInfo::Info> systemInfo() const;
    services::GuardVerdict canUnloadModule(const std::string& name) const;
    // Mutations (async, Phase 4 pattern): ONE TaskCompletedEvent each, taskId
    // prefixes "load-module:", "unload-module:", "bind-driver:", "unbind-driver:".
    // Module mutations ALSO publish ModulesChangedEvent on success.
    std::future<void> loadModule(const std::string& name);
    std::future<void> unloadModule(const std::string& name);
    std::future<void> bindDriver(const core::DeviceId& id, const std::string& driverName);
    std::future<void> unbindDriver(const core::DeviceId& id);

    // ---- Phase 6: firmware/driver updates (spec §8) ----
    // Enumerates every update provider on the TaskScheduler, rebuilds the
    // per-provider snapshot (partial failure first-class, §8.1), reconciles the
    // durable pending/reboot state (M1, §8.2), then publishes
    // UpdatesRefreshedEvent. Same future-custody contract as refresh().
    std::future<void> refreshUpdates();
    std::vector<core::UpdateProviderState> updatesSnapshot() const;  // mutex-guarded copy
    std::vector<core::PendingAction> pendingUpdateActions() const;   // durable pending set
    // systemInfo().rebootPending || ∃ pending NeedsReboot. V4: never derived
    // from the live candidate list.
    bool rebootPendingEffective() const;
    bool installActive() const;  // quit-guard input (spec §5.5)
    // Serialized in-process (spec §5.4): a second call while one is active
    // completes immediately with ok=false and never reaches the provider.
    // Publishes exactly ONE TaskCompletedEvent{taskId="install-update:"+
    // candidateId} — success and every failure alike (Phase 4 pattern) —
    // TaskProgressEvent{same taskId} during, and UpdatesChangedEvent on a
    // terminal outcome. Same future-custody contract as refresh().
    std::future<void> installUpdate(std::string providerId, std::string candidateId,
                                    core::ReleaseRef release);

    // ---- Phase 7: snapshots (backup-rollback-engine, snapshot-ui spec) ----
    // Lists snapshot metadata via the privileged channel on the TaskScheduler,
    // replaces the mutex-guarded copy, then publishes SnapshotsRefreshedEvent.
    // Null channel degrades to an empty list (read degradation, like the other
    // seams); a channel error leaves the last list intact and publishes
    // ErrorEvent instead. Same future-custody contract as refresh().
    std::future<void> refreshSnapshots();
    std::vector<core::SnapshotMeta> snapshots() const;  // mutex-guarded copy
    // The devmgrd reachability observed by the last refreshSnapshots() against a
    // real channel: nullopt when it answered, the channel's error when it did
    // not. snapshotList() is the unprivileged read every session already makes,
    // so this costs no extra round trip and never prompts. A NULL channel
    // reports nullopt — that is a build without the seam, not an outage.
    // Presentation derives the sentence from Error::code through
    // core::unavailabilityText(); the message here is the diagnostic only.
    std::optional<core::Error> daemonAvailability() const;

    // THE backend-availability instance — one per application, owned here
    // because every view needs it and BackendStatusVM logs each transition
    // exactly once. One instance per ViewModel would multiply that by the
    // number of views watching, which is precisely the per-poll spam the
    // once-per-transition rule exists to prevent. VMs read it; only this facade
    // and UpdatesVM (for its own providers) write to it.
    BackendStatusVM& backendStatus() const { return backendStatus_; }
    // Mutations (async, Phase 4 pattern): ONE TaskCompletedEvent each — success
    // and every failure alike — taskId prefixes "snapshot-create:",
    // "snapshot-restore:", "snapshot-delete:"; SnapshotsChangedEvent
    // additionally on success so every frontend view refreshes. Restore's
    // message is the per-item convergence summary: guard refusals are items in
    // it, never a failed task (ok stays true). Same future-custody contract as
    // refresh().
    std::future<void> createSnapshot(std::string label);
    std::future<void> restoreSnapshot(std::string id);
    std::future<void> deleteSnapshot(std::string id);

    // ---- beta-06: diff + restore outcome (snapshot-history/-ui specs) ----
    // Fetches SnapshotDiff(base, target) on the scheduler and caches it, then
    // publishes SnapshotDiffRefreshedEvent. Empty `target` = the live system,
    // which is what a restore preview diffs against. Deliberately async into a
    // cache like refreshSnapshots(), NOT a blocking accessor: the UIs call this
    // from the UI thread when a preview or diff view opens, and docs/DESIGN.md
    // forbids blocking I/O there. Null channel degrades to a cleared diff; a
    // channel error clears the diff and publishes ErrorEvent, so a stale diff
    // is never mistaken for the current one.
    std::future<void> refreshSnapshotDiff(std::string baseId, std::string targetId);
    // The last successfully fetched diff, or nullopt when none is cached / the
    // last fetch failed. Mutex-guarded copy.
    std::optional<core::SnapshotDiff> snapshotDiff() const;
    // The outcome of the most recent restore, retained so the UIs can compose
    // recovery guidance after the fact (the TaskCompletedEvent message alone
    // cannot carry per-item detail). Cleared by a failed restore, which has no
    // outcome to report on.
    std::optional<core::RestoreOutcome> lastRestoreOutcome() const;

    // S06 / diag-kmsg: reads device-correlated kernel logs on a worker thread.
    // Tries direct IKernelLog first; falls back to IPrivilegedChannel ONLY on
    // Permission (EPERM/EACCES, e.g. kernel.dmesg_restrict=1). Never runs on
    // startup — caller invokes on explicit user request.
    core::Result<core::KernelLogReply> readDeviceLogsSync(const core::DeviceId& id,
                                                          const core::KernelLogQuery& query,
                                                          bool interactive = true);
    std::future<core::Result<core::KernelLogReply>> deviceLog(const core::DeviceId& id,
                                                              const core::KernelLogQuery& query,
                                                              bool interactive = true);

   private:
    std::future<void> runChannelTask(
        std::string taskId, std::string okMessage, bool modulesChanged,
        std::function<core::Result<void>(pal::IPrivilegedChannel&)> call);

    // Snapshot mutation worker: null-channel degradation, ONE
    // TaskCompletedEvent, SnapshotsChangedEvent on success. `call` returns the
    // ok-message (restore: the per-item convergence summary).
    std::future<void> runSnapshotMutation(
        std::string taskId,
        std::function<core::Result<std::string>(pal::IPrivilegedChannel&)> call);

    pal::IUpdateProvider* findProvider(const std::string& providerId) const;
    // One provider's availability + candidates + M1 reconcile (refreshUpdates worker step).
    core::UpdateProviderState buildProviderState(pal::IUpdateProvider& provider);
    void reconcilePending(pal::IUpdateProvider& provider, const std::string& providerId,
                          bool enumerateSucceeded);
    // Candidates from the last successful snapshot for a provider (§8.1 retain).
    std::vector<core::UpdateCandidate> lastGoodCandidates(const std::string& providerId) const;
    void upsertPending(const core::PendingAction& action);
    // Erase this provider's pending entries whose key is absent from `reported`
    // — the positive-evidence clear (§8.2). Caller gates on query success.
    void erasePendingNotIn(const std::string& providerId,
                           const std::set<std::pair<std::string, std::string>>& reported);

    pal::IDeviceEnumerator& enumerator_;
    runtime::TaskScheduler& scheduler_;
    runtime::EventBus& bus_;
    DeviceService& service_;
    pal::IPrivilegedChannel* channel_ = nullptr;
    pal::ICriticalityProber* prober_ = nullptr;
    pal::IDriverManager* drivers_ = nullptr;
    pal::ISystemInfo* systemInfo_ = nullptr;
    pal::IKernelLog* kernelLog_ = nullptr;

    std::vector<pal::IUpdateProvider*> updateProviders_;
    pal::PlatformCapabilities capabilities_;
    mutable std::mutex updatesMutex_;  // guards updatesSnapshot_ and pending_
    std::vector<core::UpdateProviderState> updatesSnapshot_;
    // Durable pending/reboot record (M1, §8.2), keyed (providerId, deviceId).
    // THIS is the sticky set: fed by install outcomes (disposition ≠ Completed)
    // and by pendingActions() reconciliation, cleared only on positive
    // evidence. Never derived from the live candidate list (V4).
    std::map<std::pair<std::string, std::string>, core::PendingAction> pending_;
    std::atomic<bool> installActive_{false};  // serialization gate (spec §5.4)

    // Records what an unprivileged channel READ just proved about devmgrd's
    // reachability and state-store health, and feeds backendStatus_.
    // `fromDisabledList` distinguishes listDisabledDevices() (which observes
    // state.json health as well as transport reachability) from snapshotList()
    // (which stays readable while state.json is degraded, so its success clears
    // transport unreachability without clearing a standing state-store
    // degradation — preventing banner and verb-gate flapping, finding B13).
    // Mutations only ever clear on success — a failed mutation (polkit denial,
    // guard refusal) is never evidence that the daemon is unavailable.
    void observeDaemonRead(const std::optional<core::Error>& error, bool fromDisabledList);
    void observeDaemonReachable();  // any successful mutating channel call

    mutable std::mutex snapshotsMutex_;  // guards snapshots_, diff_, lastRestore_, daemon errors
    std::vector<core::SnapshotMeta> snapshots_;
    std::optional<core::Error> daemonUnreachableError_;
    std::optional<core::Error> daemonDegradedError_;
    mutable BackendStatusVM backendStatus_;
    std::optional<core::SnapshotDiff> diff_;
    std::optional<core::RestoreOutcome> lastRestore_;
};

}  // namespace devmgr::app
