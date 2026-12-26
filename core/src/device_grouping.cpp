#include "devmgr/core/device_grouping.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <utility>

#include "devmgr/core/device_presentation.hpp"

namespace devmgr::core {
namespace {

constexpr std::string_view kNoDriverHeading = "No driver";
constexpr std::string_view kParentSuffixSeparator = " — ";

std::string asciiLower(std::string_view input) {
    std::string out(input);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool isGenericUsbDriver(const std::optional<std::string>& driver) {
    if (!driver || driver->empty()) return false;
    const std::string folded = asciiLower(*driver);
    return folded == "usb" || folded == "usbccgp";
}

std::string formatRowLabel(std::string label, std::string_view displayIdentity) {
    if (!displayIdentity.empty()) {
        label += "  (";
        label += displayIdentity;
        label += ')';
    }
    return label;
}

void markCycleFrom(std::size_t start, const std::vector<std::optional<std::size_t>>& parentIndices,
                   std::vector<std::uint8_t>& state, std::vector<bool>& inCycle,
                   std::vector<std::size_t>& stack) {
    stack.clear();
    std::optional<std::size_t> cur = start;
    while (cur.has_value() && state[*cur] == 0) {
        const std::size_t idx = *cur;
        state[idx] = 1;
        stack.push_back(idx);
        cur = parentIndices[idx];
    }
    if (cur.has_value() && state[*cur] == 1) {
        const std::size_t cycleHead = *cur;
        const auto it = std::ranges::find(stack, cycleHead);
        for (auto curIt = it; curIt != stack.end(); ++curIt) inCycle[*curIt] = true;
    }
    for (const std::size_t node : stack) state[node] = 2;
}

// Marks every node on a parent-link cycle so cyclic links are discarded before
// building children or evaluating visibility.
std::vector<bool> findCyclicNodes(const std::vector<std::optional<std::size_t>>& parentIndices) {
    const std::size_t n = parentIndices.size();
    std::vector<std::uint8_t> state(n, 0);  // 0 = unvisited, 1 = on current path, 2 = done
    std::vector<bool> inCycle(n, false);
    std::vector<std::size_t> stack;
    for (std::size_t start = 0; start < n; ++start) {
        if (state[start] == 0) markCycleFrom(start, parentIndices, state, inCycle, stack);
    }
    return inCycle;
}

bool computeDriverVisibility(std::size_t idx, const DeviceSnapshotIndex& index,
                             std::string_view needle, std::vector<std::int8_t>& memo) {
    if (memo[idx] != -1) return memo[idx] == 1;
    bool anyVisibleChild = false;
    for (const std::size_t child : index.childIndices[idx]) {
        if (computeDriverVisibility(child, index, needle, memo)) anyVisibleChild = true;
    }

    bool visible = false;
    if (!index.eligibleGenericUsbParent[idx]) {
        visible = needle.empty() || index.fullHaystacks[idx].find(needle) != std::string::npos;
    } else if (!needle.empty() && !anyVisibleChild) {
        // Direct parent matching uses the parent's own fields, not inherited context.
        visible = index.directHaystacks[idx].find(needle) != std::string::npos;
    }
    memo[idx] = visible ? 1 : 0;
    return visible;
}

std::vector<DeviceGroup> groupByBus(std::span<const Device> devices,
                                    const DeviceSnapshotIndex& index, std::string_view needle) {
    static constexpr std::array<BusType, 5> kBusOrder = {
        BusType::Pci, BusType::Usb, BusType::Platform, BusType::Virtio, BusType::Other};
    std::array<std::vector<GroupedDeviceRow>, kBusOrder.size()> buckets;

    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (!needle.empty() && index.fullHaystacks[i].find(needle) == std::string::npos) continue;
        const auto it = std::ranges::find(kBusOrder, devices[i].bus);
        if (it == kBusOrder.end()) continue;
        const auto slot = static_cast<std::size_t>(std::distance(kBusOrder.begin(), it));
        buckets.at(slot).push_back(GroupedDeviceRow{
            .deviceIndex = i,
            .canonicalName = index.canonicalNames[i],
            .rowLabel = formatRowLabel(index.canonicalNames[i], index.displayIdentities[i]),
        });
    }

    std::vector<DeviceGroup> out;
    for (std::size_t slot = 0; slot < kBusOrder.size(); ++slot) {
        auto& rows = buckets.at(slot);
        if (rows.empty()) continue;
        std::ranges::stable_sort(rows, [](const GroupedDeviceRow& a, const GroupedDeviceRow& b) {
            return a.canonicalName < b.canonicalName;
        });
        out.push_back(DeviceGroup{
            .heading = std::string(displayBus(kBusOrder.at(slot))),
            .isUnboundDriver = false,
            .rows = std::move(rows),
        });
    }
    return out;
}

struct DriverGroupKey {
    bool isUnbound = false;
    std::string foldedName;
    std::string exactName;

    bool operator<(const DriverGroupKey& other) const {
        if (isUnbound != other.isUnbound) return !isUnbound;  // unbound sorts last
        if (foldedName != other.foldedName) return foldedName < other.foldedName;
        return exactName < other.exactName;
    }
};

std::string driverRowLabel(std::size_t idx, const Device& device, const DeviceSnapshotIndex& index,
                           const std::vector<std::int8_t>& memo) {
    std::string label = index.canonicalNames[idx];
    const auto parentOpt = index.parentIndices[idx];
    if (device.bus == BusType::Usb && parentOpt.has_value()) {
        const std::size_t parentIdx = *parentOpt;
        const bool parentOmitted =
            index.eligibleGenericUsbParent[parentIdx] && memo[parentIdx] != 1;
        if (parentOmitted && !index.canonicalNames[parentIdx].empty() &&
            index.canonicalNames[idx] != index.canonicalNames[parentIdx]) {
            label += kParentSuffixSeparator;
            label += index.canonicalNames[parentIdx];
        }
    }
    return formatRowLabel(std::move(label), index.displayIdentities[idx]);
}

DriverGroupKey driverGroupKeyFor(const Device& device) {
    DriverGroupKey key;
    if (const auto& driver = device.boundDriver; driver.has_value() && !driver->empty()) {
        key.isUnbound = false;
        key.foldedName = asciiLower(*driver);
        key.exactName = *driver;
    } else {
        key.isUnbound = true;
    }
    return key;
}

std::vector<DeviceGroup> groupByDriver(std::span<const Device> devices,
                                       const DeviceSnapshotIndex& index, std::string_view needle) {
    std::vector<std::int8_t> memo(devices.size(), -1);
    for (std::size_t i = 0; i < devices.size(); ++i) {
        (void)computeDriverVisibility(i, index, needle, memo);
    }

    std::map<DriverGroupKey, std::vector<GroupedDeviceRow>> buckets;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (memo[i] != 1) continue;
        buckets[driverGroupKeyFor(devices[i])].push_back(GroupedDeviceRow{
            .deviceIndex = i,
            .canonicalName = index.canonicalNames[i],
            .rowLabel = driverRowLabel(i, devices[i], index, memo),
        });
    }

    std::vector<DeviceGroup> out;
    out.reserve(buckets.size());
    for (auto& [key, rows] : buckets) {
        std::ranges::stable_sort(rows, [](const GroupedDeviceRow& a, const GroupedDeviceRow& b) {
            return a.canonicalName < b.canonicalName;
        });
        out.push_back(DeviceGroup{
            .heading = key.isUnbound ? std::string(kNoDriverHeading) : key.exactName,
            .isUnboundDriver = key.isUnbound,
            .rows = std::move(rows),
        });
    }
    return out;
}

void resolveParentLinks(std::span<const Device> devices,
                        const std::unordered_map<std::string_view, std::size_t>& idToIndex,
                        DeviceSnapshotIndex& index) {
    const std::size_t n = devices.size();
    for (std::size_t i = 0; i < n; ++i) {
        const auto& parentOpt = devices[i].parent;
        if (!parentOpt.has_value() || parentOpt->value.empty()) continue;
        const auto it = idToIndex.find(parentOpt->value);
        if (it == idToIndex.end() || it->second == i) continue;  // ignore dangling/self links
        index.parentIndices[i] = it->second;
    }

    const std::vector<bool> inCycle = findCyclicNodes(index.parentIndices);
    for (std::size_t i = 0; i < n; ++i) {
        if (inCycle[i]) index.parentIndices[i].reset();
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (const auto parentOpt = index.parentIndices[i]; parentOpt.has_value()) {
            index.childIndices[*parentOpt].push_back(i);
        }
    }
}

std::string buildDirectHaystack(const Device& device, std::string_view canonicalName) {
    // Preserve the exact legacy haystack prefix and field order.
    std::string raw = std::string(canonicalName) + " " + device.name + " " + device.vendorId + ":" +
                      device.productId + " " + to_string(device.bus);
    if (!device.hardwareId.empty()) {
        raw += ' ';
        raw += device.hardwareId;
    }
    if (const auto& driver = device.boundDriver; driver.has_value() && !driver->empty()) {
        raw += ' ';
        raw += *driver;
    }
    if (!device.nativeId.empty()) {
        raw += ' ';
        raw += device.nativeId;
    }
    return asciiLower(raw);
}

void populateFullHaystacks(std::span<const Device> devices, DeviceSnapshotIndex& index) {
    for (std::size_t i = 0; i < devices.size(); ++i) {
        index.fullHaystacks[i] = index.directHaystacks[i];
        const auto parentOpt = index.parentIndices[i];
        if (devices[i].bus != BusType::Usb || !parentOpt.has_value()) continue;
        const std::size_t parentIdx = *parentOpt;
        if (index.eligibleGenericUsbParent[parentIdx] && !index.canonicalNames[parentIdx].empty()) {
            index.fullHaystacks[i] += ' ';
            index.fullHaystacks[i] += asciiLower(index.canonicalNames[parentIdx]);
        }
    }
}

}  // namespace

std::string_view displayDeviceView(DeviceView view) {
    switch (view) {
        case DeviceView::Bus:
            return "Bus";
        case DeviceView::Driver:
            return "Driver";
    }
    return "Bus";
}

std::string groupHeadingRow(std::string_view heading) {
    return "── " + std::string(heading) + " ──";
}

std::string noDevicesMatchText(std::string_view filter) {
    return "No devices match \"" + std::string(filter) + "\"";
}

DeviceSnapshotIndex buildDeviceSnapshotIndex(std::span<const Device> devices) {
    const std::size_t n = devices.size();
    DeviceSnapshotIndex index;
    index.canonicalNames.resize(n);
    index.displayIdentities.resize(n);
    index.parentIndices.resize(n);
    index.childIndices.resize(n);
    index.eligibleGenericUsbParent.assign(n, false);
    index.directHaystacks.resize(n);
    index.fullHaystacks.resize(n);

    std::unordered_map<std::string_view, std::size_t> idToIndex;
    idToIndex.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        index.canonicalNames[i] = displayDeviceName(devices[i]);
        index.displayIdentities[i] = displayDeviceIdentity(devices[i]);
        if (!devices[i].id.value.empty()) idToIndex.emplace(devices[i].id.value, i);
    }

    resolveParentLinks(devices, idToIndex, index);

    for (std::size_t i = 0; i < n; ++i) {
        index.eligibleGenericUsbParent[i] = devices[i].bus == BusType::Usb &&
                                            isGenericUsbDriver(devices[i].boundDriver) &&
                                            !index.childIndices[i].empty();
        index.directHaystacks[i] = buildDirectHaystack(devices[i], index.canonicalNames[i]);
    }
    populateFullHaystacks(devices, index);
    return index;
}

std::vector<std::size_t> filterDeviceIndices(const DeviceSnapshotIndex& index,
                                             std::string_view filter) {
    const std::string needle = asciiLower(filter);
    std::vector<std::size_t> out;
    out.reserve(index.fullHaystacks.size());
    for (std::size_t i = 0; i < index.fullHaystacks.size(); ++i) {
        if (needle.empty() || index.fullHaystacks[i].find(needle) != std::string::npos)
            out.push_back(i);
    }
    return out;
}

std::vector<DeviceGroup> groupDevices(std::span<const Device> devices,
                                      const DeviceSnapshotIndex& index, DeviceView view,
                                      std::string_view filter) {
    if (devices.size() != index.canonicalNames.size()) return {};
    const std::string needle = asciiLower(filter);
    if (view == DeviceView::Driver) return groupByDriver(devices, index, needle);
    return groupByBus(devices, index, needle);
}

}  // namespace devmgr::core
