#include "devmgr/daemon/enforcement_service.hpp"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <optional>
#include <system_error>
#include <vector>

#include <spdlog/spdlog.h>

#include "devmgr/daemon/sysfs_device_probe.hpp"
#include "devmgr/services/critical_device_guard.hpp"
#include "devmgr/services/device_key.hpp"

namespace devmgr::daemon {
namespace fs = std::filesystem;

namespace {
std::optional<core::DisabledDeviceEntry> findEntryByKey(const StateStore& store,
                                                        const core::DeviceKey& key) {
    for (const auto& e : store.entries()) {
        if (e.key == key) return e;
    }
    return std::nullopt;
}

void updateReappliedMetadata(StateStore& store, const core::DisabledDeviceEntry& entry,
                             const std::string& nativeId) {
    if (entry.lastSysfsPath != nativeId) {
        if (auto r = store.setLastSysfsPath(entry.key, nativeId).toResult(); !r)
            spdlog::warn("enforcement: cannot update path: {}", r.error().message);
    }
    if (entry.guardSuspended) {
        if (auto r = store.setGuardSuspended(entry.key, false).toResult(); !r)
            spdlog::warn("enforcement: cannot clear suspension: {}", r.error().message);
    }
}
}  // namespace

EnforcementService::EnforcementService(pal::IDeviceEnumerator& enumerator,
                                       pal::IDeviceController& controller,
                                       pal::ICriticalityProber& prober, StateStore& store,
                                       std::mutex& applyMutex)
    : enumerator_(enumerator),
      controller_(controller),
      prober_(prober),
      store_(store),
      applyMutex_(applyMutex) {}

void EnforcementService::sweep() {
    try {
        if (store_.isDegraded()) {
            spdlog::warn("enforcement sweep skipped: {}", store_.degradedError().message);
            return;
        }
        auto enumerated = enumerator_.enumerate();
        if (!enumerated) {
            spdlog::warn("enforcement sweep: enumeration failed: {}", enumerated.error().message);
            enumerated = std::vector<core::Device>{};
        }
        for (const auto& entry : store_.entries()) {
            try {
                const auto match = std::ranges::find_if(*enumerated, [&](const core::Device& dev) {
                    return services::matchesDevice(entry.key, dev) ||
                           entry.lastSysfsPath == dev.nativeId;
                });
                if (match != enumerated->end()) {
                    maybeReapply(entry.key, *match);
                    continue;
                }
                std::error_code ec;
                if (entry.lastSysfsPath.empty() || !fs::is_directory(entry.lastSysfsPath, ec))
                    continue;
                maybeReapply(entry.key, deviceFromSysfs(entry.lastSysfsPath));
            } catch (const std::exception& e) {
                spdlog::error("enforcement sweep failed for {}: {}", entry.lastSysfsPath, e.what());
            } catch (...) {
                spdlog::error("enforcement sweep failed for {}: unknown exception",
                              entry.lastSysfsPath);
            }
        }
    } catch (const std::exception& e) {
        spdlog::error("enforcement sweep failed: {}", e.what());
    } catch (...) {
        spdlog::error("enforcement sweep failed: unknown exception");
    }
}

void EnforcementService::onHotplug(const pal::HotplugEvent& event) {
    try {
        if (store_.isDegraded()) return;
        if (event.action == pal::HotplugEvent::Action::Removed) return;
        const auto entry = store_.findFor(event.device);
        if (!entry) return;
        maybeReapply(entry->key, event.device);
    } catch (const std::exception& e) {
        spdlog::error("enforcement hotplug failed for {}: {}", event.device.nativeId, e.what());
    } catch (...) {
        spdlog::error("enforcement hotplug failed for {}: unknown exception",
                      event.device.nativeId);
    }
}

void EnforcementService::maybeReapply(const core::DeviceKey& key, const core::Device& device) {
    // Lock -> probe -> re-read by key -> recompute needsApply -> guard -> act
    // -> store writes: closing B10 and keeping every StateStore mutation
    // serialized under applyMutex_.
    const std::scoped_lock lock(applyMutex_);
    if (store_.isDegraded()) return;
    auto facts = prober_.probe();
    if (!facts) {
        spdlog::warn("enforcement: prober failed for {}: {}", device.nativeId,
                     facts.error().message);
        return;
    }
    const auto entry = findEntryByKey(store_, key);
    if (!entry) return;

    const bool needsApply = entry->mechanism == "authorized"
                                ? device.status != core::DeviceStatus::Disabled
                                : device.boundDriver.has_value();
    if (!needsApply) return;

    const auto verdict = services::evaluateDisable(*facts, device.nativeId);
    if (!verdict.allowed) {
        spdlog::warn("enforcement suspended for {}: {}", device.nativeId, verdict.reason);
        if (auto r = store_.setGuardSuspended(entry->key, true).toResult(); !r)
            spdlog::warn("enforcement: cannot persist suspension: {}", r.error().message);
        return;
    }

    auto applied = controller_.setEnabled(device.nativeId, false, "");
    if (!applied) {  // log-and-continue: never crash the daemon over one device
        spdlog::warn("enforcement: re-apply failed for {}: {}", device.nativeId,
                     applied.error().message);
        return;
    }
    spdlog::info("enforcement: re-disabled {}", device.nativeId);
    updateReappliedMetadata(store_, *entry, device.nativeId);
}

}  // namespace devmgr::daemon
