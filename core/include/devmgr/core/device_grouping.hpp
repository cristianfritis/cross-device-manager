#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "devmgr/core/models.hpp"

namespace devmgr::core {

// Supported Devices collection views (device-views spec).
// Bus is always the non-persistent session default.
enum class DeviceView : std::uint8_t { Bus, Type, Connection, Driver };

// Cross-platform functional device categories for the Type view and native
// category icons.
enum class DeviceCategory : std::uint8_t {
    Display,
    Storage,
    Network,
    Audio,
    Usb,
    Input,
    System,
    Other,
};

// Human-readable view title ("Bus" / "Type" / "Connection" / "Driver"),
// functional category title, and shared no-match feedback.
std::string_view displayDeviceView(DeviceView view);
DeviceCategory classifyDeviceCategory(const Device& device);
std::string_view displayDeviceCategory(DeviceCategory category);
std::string groupHeadingRow(std::string_view heading);
std::string noDevicesMatchText(std::string_view filter);

// One visible device row produced by groupDevices().
// `canonicalName` is always core::displayDeviceName(device) — never decorated
// with the Driver-only parent suffix or display identity.
// `rowLabel` is the shared list label: canonicalName, optionally plus
// " — <parent canonical name>" in Driver for qualifying USB children, followed
// by "  (<identity>)" when displayDeviceIdentity(device) is nonempty.
// In Connection view, `depth` (0 = root under bus, 1+ = nested child) and
// `parentDeviceIndex` encode the physical parent-child hierarchy.
struct GroupedDeviceRow {
    std::size_t deviceIndex = 0;
    std::string canonicalName;
    std::string rowLabel;
    int depth = 0;
    std::optional<std::size_t> parentDeviceIndex;
};

// One non-empty group in Bus, Type, Connection, or Driver order.
// In Driver view, a real driver literally named "No driver" has
// isUnboundDriver == false, distinct from the final unbound group
// (isUnboundDriver == true, heading == "No driver").
struct DeviceGroup {
    std::string heading;
    bool isUnboundDriver = false;
    DeviceCategory category = DeviceCategory::Other;
    std::optional<BusType> busHint;
    std::vector<GroupedDeviceRow> rows;
};

// Pure snapshot-lifetime index built once per inventory snapshot.
// Rebuilt when the snapshot changes — never per filter keystroke or view switch.
struct DeviceSnapshotIndex {
    std::vector<std::string> canonicalNames;
    std::vector<std::string> displayIdentities;
    std::vector<std::optional<std::size_t>> parentIndices;
    std::vector<std::vector<std::size_t>> childIndices;
    std::vector<bool> eligibleGenericUsbParent;
    // Direct lowercased haystack: old prefix + nonempty hardwareId/boundDriver/nativeId.
    std::vector<std::string> directHaystacks;
    // Full lowercased haystack: directHaystack + eligible generic USB parent canonical name
    // for USB children only.
    std::vector<std::string> fullHaystacks;
};

DeviceSnapshotIndex buildDeviceSnapshotIndex(std::span<const Device> devices);

// Stable-order flat filter over the original snapshot sequence (no sorting,
// grouping, parent omission, or label suffixes). Uses the same substring
// predicate as groupDevices().
std::vector<std::size_t> filterDeviceIndices(const DeviceSnapshotIndex& index,
                                             std::string_view filter);

// Shared Bus / Driver grouping over `devices` and its prebuilt `index`.
std::vector<DeviceGroup> groupDevices(std::span<const Device> devices,
                                      const DeviceSnapshotIndex& index, DeviceView view,
                                      std::string_view filter);

}  // namespace devmgr::core
