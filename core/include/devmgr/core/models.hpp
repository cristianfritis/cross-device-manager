#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace devmgr::core {

struct DeviceId {
    std::string value;
};
inline bool operator==(const DeviceId& a, const DeviceId& b) {
    return a.value == b.value;
}

enum class DeviceStatus { Active, Disabled, Transitioning, Error, Unknown };
enum class BusType { Pci, Usb, Platform, Virtio, Other };
enum class DriverKind { KernelModule, Firmware, Package, Builtin };
enum class PciePowerState { Unknown, D0, D3Hot, D3Cold };

struct PcieLink {
    int currentWidth = 0;
    int maxWidth = 0;
    // Link speeds in units of 0.1 GT/s (e.g. 25 = 2.5 GT/s, 80 = 8.0 GT/s, 160 = 16.0 GT/s).
    int currentSpeedTenthsGt = 0;
    int maxSpeedTenthsGt = 0;
    std::optional<int> upstreamMaxWidth;
    std::optional<int> upstreamMaxSpeedTenthsGt;
    PciePowerState powerState = PciePowerState::Unknown;

    friend bool operator==(const PcieLink&, const PcieLink&) = default;
};

struct IommuGroupRef {
    int groupId = -1;
    int memberCount = 0;

    friend bool operator==(const IommuGroupRef&, const IommuGroupRef&) = default;
};

struct ProblemDiagnostic {
    std::uint32_t code = 0;
    std::string summary;
    std::string guidance;

    friend bool operator==(const ProblemDiagnostic&, const ProblemDiagnostic&) = default;
};

const char* to_string(DeviceStatus status);
const char* to_string(BusType bus);
const char* to_string(DriverKind kind);

// User-facing bus label: acronyms upper-cased (USB, PCI), proper nouns
// title-cased (Platform, Virtio, Other). The single source of truth for how a
// bus reads to a user, so lists, details, and status prose never disagree on
// casing (DESIGN.md §10 "Consistent device presentation"). Distinct from
// to_string(BusType), which is the enum-name form used for keys and haystacks.
const char* displayBus(BusType bus);

struct Device {
    DeviceId id;
    BusType bus = BusType::Other;
    std::string name;
    // Opaque, platform-native, stable device identifier. The platform layer
    // decides its shape and nothing above the PAL parses it: a canonical sysfs
    // path on Linux, a device instance ID on Windows. Use core::identityTail()
    // when a positional fragment is needed — never a hard-coded separator.
    std::string nativeId;
    // The platform's primary hardware-matching string, the one a driver
    // database is keyed by: the kernel's MODALIAS string on Linux, the first
    // (most specific) hardware ID on Windows. Empty when none is reported.
    std::string hardwareId;
    std::string vendorId;
    std::string productId;
    std::string serial;
    std::optional<DeviceId> parent;
    DeviceStatus status = DeviceStatus::Unknown;
    std::optional<std::string> boundDriver;
    std::map<std::string, std::string> properties;
    std::optional<std::string> errorNote;
    // Read-only hardware diagnostics (diag-hardware / S05): raw facts filled by
    // the platform enumerator and judged purely in core/diagnostics.hpp.
    std::optional<PcieLink> pcieLink;
    std::optional<IommuGroupRef> iommuGroup;
    // Matching kernel modules for hardwareId when no driver is bound; nullopt
    // means "not looked up" (driver bound, no modalias, or unsupported platform).
    std::optional<std::vector<std::string>> aliasModules;
    std::optional<ProblemDiagnostic> problem;

    friend bool operator==(const Device&, const Device&) = default;
};

struct Driver {
    std::string name;
    DriverKind kind = DriverKind::KernelModule;
    std::string version;
    std::string path;
    bool loaded = false;
    bool isSigned = false;
    std::optional<std::string> signer;
    std::optional<std::string> availableUpdate;
    std::vector<std::string> dependencies;
};

struct LoadedModule {
    std::string name;
    std::uint64_t sizeBytes = 0;
    long refCount = 0;
    std::vector<std::string> holders;
    friend bool operator==(const LoadedModule&, const LoadedModule&) = default;
};

struct ModprobeInfo {
    std::optional<std::string> options;  // concatenated modprobe.d options, nullopt if none
    bool blacklisted = false;
    friend bool operator==(const ModprobeInfo&, const ModprobeInfo&) = default;
};

// Tiered identity (spec §5.1): serial tuple when serial != "", else position
// validated by vendor/product. Field values are lowercase hex ids WITHOUT 0x
// (mapper convention) and the bus string from services::keyBusString().
struct DeviceKey {
    std::string bus;  // "usb" | "pci" | "platform" | "virtio" | "other"
    std::string vendorId;
    std::string productId;
    std::string serial;    // "" => positional matching
    std::string position;  // usb port chain "2-1.4" | pci address "0000:03:00.0"
    friend bool operator==(const DeviceKey&, const DeviceKey&) = default;
};

struct DisabledDeviceEntry {
    DeviceKey key;
    std::string mechanism;   // "authorized" | "unbind"
    std::string lastDriver;  // "" when unknown (plain drivers_probe rebind)
    // Deliberately NOT renamed with Device::nativeId: this field mirrors the
    // persisted `last_sysfs_path` key and the D-Bus entry map, both frozen at
    // ApiVersion 4, and both Linux-only surfaces. Display/debug + fallback match.
    std::string lastSysfsPath;
    std::int64_t disabledAtUtc = 0;
    bool guardSuspended = false;
    friend bool operator==(const DisabledDeviceEntry&, const DisabledDeviceEntry&) = default;
};

}  // namespace devmgr::core

template <>
struct std::hash<devmgr::core::DeviceId> {
    std::size_t operator()(const devmgr::core::DeviceId& id) const noexcept {
        return std::hash<std::string>{}(id.value);
    }
};
