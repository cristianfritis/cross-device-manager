#include "devmgr/platform/linux/dbus_privileged_channel.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <sdbus-c++/sdbus-c++.h>

#include "devmgr/core/snapshot_json.hpp"
#include "devmgr/platform/linux/dbus_contract.hpp"

namespace {
// Read-only listings answer from memory/disk; mutating verbs may sit behind
// an interactive polkit prompt (minutes), matching the Phase 4/5 verbs.
constexpr int kListVerbTimeoutSeconds = 5;

std::string apiTooOldMessage(std::uint32_t api, std::uint32_t minVersion) {
    return "devmgrd too old (API " + std::to_string(api) + " < " + std::to_string(minVersion) +
           ") — restart the daemon";
}

std::unique_ptr<sdbus::IProxy> makeProxy(devmgr::platform_linux::DbusPrivilegedChannel::Bus bus) {
    auto connection = bus == devmgr::platform_linux::DbusPrivilegedChannel::Bus::Session
                          ? sdbus::createSessionBusConnection()
                          : sdbus::createSystemBusConnection();
    return sdbus::createProxy(std::move(connection),
                              sdbus::ServiceName{devmgr::platform_linux::kBusName},
                              sdbus::ObjectPath{devmgr::platform_linux::kObjectPath});
}
}  // namespace

namespace devmgr::platform_linux {

DbusPrivilegedChannel::DbusPrivilegedChannel(Bus bus) : bus_(bus) {}

core::Result<void> DbusPrivilegedChannel::setDeviceEnabled(const core::Device& device,
                                                           bool enabled) {
    try {
        auto connection = bus_ == Bus::Session ? sdbus::createSessionBusConnection()
                                               : sdbus::createSystemBusConnection();
        auto proxy = sdbus::createProxy(std::move(connection), sdbus::ServiceName{kBusName},
                                        sdbus::ObjectPath{kObjectPath});
        proxy->callMethod("SetDeviceEnabled")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(device.nativeId, enabled)
            .withTimeout(std::chrono::minutes(2));
        return {};
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<void> DbusPrivilegedChannel::ensureApi(std::uint32_t minVersion) {
    {
        const std::scoped_lock lock(cacheMutex_);
        if (cachedApi_) {
            if (*cachedApi_ >= minVersion) return {};
            return core::makeError(core::Error::Code::Unsupported,
                                   apiTooOldMessage(*cachedApi_, minVersion));
        }
    }
    try {
        auto proxy = makeProxy(bus_);
        const sdbus::Variant v =
            proxy->getProperty("ApiVersion").onInterface(sdbus::InterfaceName{kInterfaceName});
        const auto api = v.get<std::uint32_t>();
        const std::scoped_lock lock(cacheMutex_);
        cachedApi_ = api;
        if (api >= minVersion) return {};
        return core::makeError(core::Error::Code::Unsupported, apiTooOldMessage(api, minVersion));
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<void> DbusPrivilegedChannel::loadModule(const std::string& name) {
    if (auto api = ensureApi(2); !api) return api;
    try {
        auto proxy = makeProxy(bus_);
        proxy->callMethod("LoadModule")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(name)
            .withTimeout(std::chrono::minutes(2));
        return {};
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<void> DbusPrivilegedChannel::unloadModule(const std::string& name) {
    if (auto api = ensureApi(2); !api) return api;
    try {
        auto proxy = makeProxy(bus_);
        proxy->callMethod("UnloadModule")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(name)
            .withTimeout(std::chrono::minutes(2));
        return {};
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<void> DbusPrivilegedChannel::bindDriver(const core::Device& device,
                                                     const std::string& driverName) {
    if (auto api = ensureApi(2); !api) return api;
    try {
        auto proxy = makeProxy(bus_);
        proxy->callMethod("BindDriver")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(device.nativeId, driverName)
            .withTimeout(std::chrono::minutes(2));
        return {};
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<void> DbusPrivilegedChannel::unbindDriver(const core::Device& device) {
    if (auto api = ensureApi(2); !api) return api;
    try {
        auto proxy = makeProxy(bus_);
        proxy->callMethod("UnbindDriver")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(device.nativeId)
            .withTimeout(std::chrono::minutes(2));
        return {};
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<std::vector<core::DisabledDeviceEntry>> DbusPrivilegedChannel::listDisabledDevices() {
    if (auto api = ensureApi(2); !api) return tl::unexpected(api.error());
    try {
        auto proxy = makeProxy(bus_);
        std::vector<std::map<std::string, sdbus::Variant>> raw;
        proxy->callMethod("ListDisabledDevices")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withTimeout(std::chrono::seconds(kListVerbTimeoutSeconds))
            .storeResultsTo(raw);
        std::vector<core::DisabledDeviceEntry> out;
        for (const auto& m : raw) {
            core::DisabledDeviceEntry e;
            e.key.bus = m.at("bus").get<std::string>();
            e.key.vendorId = m.at("vendor_id").get<std::string>();
            e.key.productId = m.at("product_id").get<std::string>();
            e.key.serial = m.at("serial").get<std::string>();
            e.key.position = m.at("position").get<std::string>();
            e.mechanism = m.at("mechanism").get<std::string>();
            e.lastDriver = m.at("last_driver").get<std::string>();
            e.lastSysfsPath = m.at("last_sysfs_path").get<std::string>();  // frozen contract key
            e.disabledAtUtc = m.at("disabled_at_utc").get<std::int64_t>();
            e.guardSuspended = m.at("guard_suspended").get<bool>();
            out.push_back(std::move(e));
        }
        return out;
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    } catch (const std::exception& e) {
        // Defense vs a future daemon omitting keys: m.at() throws
        // std::out_of_range, which must not escape the never-throws Result
        // contract nor kill the facade refresh worker (Phase 5 review T9 m-1).
        return tl::unexpected(
            core::makeError(core::Error::Code::Io,
                            std::string{"malformed ListDisabledDevices reply: "} + e.what()));
    }
}

core::Result<std::vector<core::SnapshotMeta>> DbusPrivilegedChannel::snapshotList() {
    if (auto api = ensureApi(3); !api) return tl::unexpected(api.error());
    try {
        auto proxy = makeProxy(bus_);
        std::string json;
        proxy->callMethod("SnapshotList")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withTimeout(std::chrono::seconds(kListVerbTimeoutSeconds))
            .storeResultsTo(json);
        return core::snapshotListFromJson(json);
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — two snapshot ids
core::Result<core::SnapshotDiff> DbusPrivilegedChannel::snapshotDiff(const std::string& baseId,
                                                                     const std::string& targetId) {
    if (auto api = ensureApi(4); !api) return tl::unexpected(api.error());
    try {
        auto proxy = makeProxy(bus_);
        std::string json;
        proxy->callMethod("SnapshotDiff")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(baseId, targetId)
            .withTimeout(std::chrono::seconds(kListVerbTimeoutSeconds))
            .storeResultsTo(json);
        return core::snapshotDiffFromJson(json);
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<std::string> DbusPrivilegedChannel::snapshotCreate(const std::string& label) {
    if (auto api = ensureApi(3); !api) return tl::unexpected(api.error());
    try {
        auto proxy = makeProxy(bus_);
        std::string id;
        proxy->callMethod("SnapshotCreate")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(label)
            .withTimeout(std::chrono::minutes(2))
            .storeResultsTo(id);
        return id;
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<core::RestoreOutcome> DbusPrivilegedChannel::snapshotRestore(const std::string& id) {
    if (auto api = ensureApi(3); !api) return tl::unexpected(api.error());
    try {
        auto proxy = makeProxy(bus_);
        std::string json;
        proxy->callMethod("SnapshotRestore")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(id)
            .withTimeout(std::chrono::minutes(2))
            .storeResultsTo(json);
        return core::restoreOutcomeFromJson(json);
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<void> DbusPrivilegedChannel::snapshotDelete(const std::string& id) {
    if (auto api = ensureApi(3); !api) return api;
    try {
        auto proxy = makeProxy(bus_);
        proxy->callMethod("SnapshotDelete")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(id)
            .withTimeout(std::chrono::minutes(2));
        return {};
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    }
}

core::Result<core::KernelLogReply> DbusPrivilegedChannel::readDeviceLogs(
    const std::string& nativeId, const core::KernelLogQuery& query, bool interactive) {
    if (auto api = ensureApi(5); !api) return tl::unexpected(api.error());
    try {
        auto proxy = makeProxy(bus_);
        std::vector<std::map<std::string, sdbus::Variant>> rawRecords;
        std::map<std::string, sdbus::Variant> rawMeta;
        proxy->callMethod("ReadDeviceLogs")
            .onInterface(sdbus::InterfaceName{kInterfaceName})
            .withArguments(nativeId, query.afterSeq, query.fromStart, query.limit, interactive)
            .withTimeout(std::chrono::minutes(2))
            .storeResultsTo(rawRecords, rawMeta);

        core::KernelLogReply reply;
        reply.records.reserve(rawRecords.size());
        for (const auto& m : rawRecords) {
            core::KernelLogRecord rec;
            rec.seq = m.at("seq").get<std::uint64_t>();
            rec.priority = m.at("priority").get<std::uint32_t>();
            rec.facility = m.at("facility").get<std::uint32_t>();
            rec.timestampUs = m.at("timestamp_us").get<std::uint64_t>();
            rec.text = m.at("text").get<std::string>();
            rec.deviceKey = m.at("device_key").get<std::string>();
            reply.records.push_back(std::move(rec));
        }

        reply.meta.lost = rawMeta.at("lost").get<bool>();
        reply.meta.truncated = rawMeta.at("truncated").get<bool>();
        reply.meta.firstAvailableSeq = rawMeta.at("first_available_seq").get<std::uint64_t>();
        reply.meta.keySetTruncated = rawMeta.at("key_set_truncated").get<bool>();
        if (const auto it = rawMeta.find("next_seq"); it != rawMeta.end()) {
            reply.meta.nextSeq = it->second.get<std::uint64_t>();
        } else {
            // Part A.4: next_seq may be omitted ONLY on an empty initial scan
            // with truncated=false and first_available_seq=0.
            const bool allowedEmptyInitial = query.fromStart && reply.records.empty() &&
                                             !reply.meta.truncated &&
                                             reply.meta.firstAvailableSeq == 0ULL;
            if (!allowedEmptyInitial) {
                return core::makeError(core::Error::Code::Io,
                                       "malformed ReadDeviceLogs reply: missing required next_seq");
            }
        }
        return reply;
    } catch (const sdbus::Error& e) {
        return tl::unexpected(coreErrorFor(std::string{e.getName()}, std::string{e.getMessage()}));
    } catch (const std::exception& e) {
        return core::makeError(core::Error::Code::Io,
                               std::string{"malformed ReadDeviceLogs reply: "} + e.what());
    }
}

}  // namespace devmgr::platform_linux
