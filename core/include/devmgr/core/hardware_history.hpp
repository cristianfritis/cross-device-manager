#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "devmgr/core/models.hpp"
#include "devmgr/core/result.hpp"

namespace devmgr::core {

// Cross-boot hardware inventory history & comparison (A03).
// Deliberately separate schema and storage from restorable daemon snapshots:
// observations are unprivileged, read-only hardware records for tracking
// kernel, driver, and hardware changes across reboots.

struct HardwareDeviceRecord {
    std::string id;
    std::string nativeId;
    std::string name;
    std::string bus;
    std::string status;
    std::string vidPid;
    std::string driver;
    std::string pcieStatus;
    std::string problemSummary;

    friend bool operator==(const HardwareDeviceRecord&, const HardwareDeviceRecord&) = default;
};

struct HardwareObservation {
    std::string id;
    std::string capturedAtUtc;
    std::string bootId;
    std::string osVersion;
    std::string kernelVersion;
    std::vector<HardwareDeviceRecord> devices;
    std::size_t loadedModuleCount = 0;

    friend bool operator==(const HardwareObservation&, const HardwareObservation&) = default;
};

struct HardwareDeviceChange {
    std::string id;
    std::string name;
    std::vector<std::string> fieldDeltas;
};

struct HardwareDiff {
    std::string olderId;
    std::string newerId;
    std::optional<std::pair<std::string, std::string>> kernelChange;
    std::vector<HardwareDeviceRecord> added;
    std::vector<HardwareDeviceRecord> removed;
    std::vector<HardwareDeviceChange> changed;

    bool empty() const {
        return !kernelChange.has_value() && added.empty() && removed.empty() && changed.empty();
    }
};

HardwareObservation buildHardwareObservation(std::string id, std::string capturedAtUtc,
                                             std::string bootId, std::string osVersion,
                                             std::string kernelVersion,
                                             const std::vector<Device>& devices,
                                             std::size_t loadedModuleCount = 0);

HardwareDiff diffHardwareObservations(const HardwareObservation& older,
                                      const HardwareObservation& newer);

std::string hardwareObservationToJson(const HardwareObservation& obs);
Result<HardwareObservation> hardwareObservationFromJson(std::string_view jsonText);
std::string hardwareDiffToJson(const HardwareDiff& diff);
std::string formatHardwareDiffText(const HardwareDiff& diff);

// Unprivileged local store (typically $XDG_STATE_HOME/devmgr/hardware-history).
Result<std::filesystem::path> saveHardwareObservation(const std::filesystem::path& storeDir,
                                                      const HardwareObservation& obs);
Result<std::vector<HardwareObservation>> listHardwareObservations(
    const std::filesystem::path& storeDir);

}  // namespace devmgr::core
