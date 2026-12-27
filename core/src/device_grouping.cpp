#include "devmgr/core/device_grouping.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <unordered_map>
#include <utility>

#include "devmgr/core/device_detail_fields.hpp"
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
            .category = DeviceCategory::Other,
            .busHint = kBusOrder.at(slot),
            .rows = std::move(rows),
        });
    }
    return out;
}

bool containsAny(std::string_view haystack, std::initializer_list<std::string_view> needles) {
    return std::ranges::any_of(
        needles, [&](std::string_view n) { return haystack.find(n) != std::string_view::npos; });
}

bool startsWithAny(std::string_view text, std::initializer_list<std::string_view> prefixes) {
    return std::ranges::any_of(prefixes, [&](std::string_view p) { return text.starts_with(p); });
}

std::optional<DeviceCategory> categoryFromDriver(std::string_view driver) {
    if (driver.empty()) return std::nullopt;
    if (startsWithAny(driver,
                      {"amdgpu", "i915", "nouveau", "nvidia", "radeon", "virtio-gpu", "virtio_gpu",
                       "bochs", "qxl", "simple-framebuffer", "efi-framebuffer", "dxgkrnl"}) ||
        driver == "xe")
        return DeviceCategory::Display;
    if (startsWithAny(
            driver, {"nvme", "ahci", "ata_", "usb-storage", "uas", "virtio-blk", "virtio_blk",
                     "virtio-scsi", "virtio_scsi", "mmc_block", "sdhci", "stornvme", "storahci"}) ||
        driver == "sd")
        return DeviceCategory::Storage;
    if (startsWithAny(driver, {"iwl", "mt79", "ath1", "rtw", "r816", "r815", "e1000", "igc", "igb",
                               "ixgbe", "virtio-net", "virtio_net", "cdc_ether", "cdc_ncm", "btusb",
                               "bluetooth", "rtl8"}))
        return DeviceCategory::Network;
    if (startsWithAny(driver, {"snd_", "snd-", "acp_", "hdaudio"})) return DeviceCategory::Audio;
    if (startsWithAny(driver, {"usbhid", "hid-", "hid_", "i2c_hid", "i8042", "atkbd", "psmouse",
                               "synaptics", "uvcvideo"}))
        return DeviceCategory::Input;
    if (startsWithAny(driver, {"xhci", "ehci", "ohci", "uhci", "thunderbolt", "ucsi_"}) ||
        driver == "hub" || driver == "usb" || driver == "usbccgp")
        return DeviceCategory::Usb;
    if (startsWithAny(driver,
                      {"pcieport", "acpi", "battery", "button", "thermal", "fan", "ccp", "amd_sfh",
                       "k10temp", "piix4", "i2c_", "lpc_", "sp5100", "pinctrl", "processor"}) ||
        driver == "ac")
        return DeviceCategory::System;
    return std::nullopt;
}

std::optional<DeviceCategory> categoryFromClass(std::string_view cls) {
    if (cls.empty()) return std::nullopt;
    if (containsAny(cls, {"display", "gpu"})) return DeviceCategory::Display;
    if (containsAny(cls, {"disk", "scsi", "hdc", "storage", "nvme"}))
        return DeviceCategory::Storage;
    if (containsAny(cls, {"net", "bluetooth", "wlan", "wireless"})) return DeviceCategory::Network;
    if (containsAny(cls, {"media", "audio", "sound"})) return DeviceCategory::Audio;
    if (containsAny(cls, {"keyboard", "mouse", "hid", "camera", "image"}))
        return DeviceCategory::Input;
    if (containsAny(cls, {"usb"})) return DeviceCategory::Usb;
    if (containsAny(cls, {"system", "battery", "acpi", "firmware"})) return DeviceCategory::System;
    return std::nullopt;
}

std::vector<DeviceGroup> groupByType(std::span<const Device> devices,
                                     const DeviceSnapshotIndex& index, std::string_view needle) {
    static constexpr std::array<DeviceCategory, 8> kCategoryOrder = {
        DeviceCategory::Display, DeviceCategory::Storage, DeviceCategory::Network,
        DeviceCategory::Audio,   DeviceCategory::Usb,     DeviceCategory::Input,
        DeviceCategory::System,  DeviceCategory::Other};
    std::array<std::vector<GroupedDeviceRow>, kCategoryOrder.size()> buckets;

    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (!needle.empty() && index.fullHaystacks[i].find(needle) == std::string::npos) continue;
        const DeviceCategory cat = classifyDeviceCategory(devices[i]);
        const auto it = std::ranges::find(kCategoryOrder, cat);
        const auto slot = static_cast<std::size_t>(std::distance(kCategoryOrder.begin(), it));
        buckets.at(slot).push_back(GroupedDeviceRow{
            .deviceIndex = i,
            .canonicalName = index.canonicalNames[i],
            .rowLabel = formatRowLabel(index.canonicalNames[i], index.displayIdentities[i]),
        });
    }

    std::vector<DeviceGroup> out;
    for (std::size_t slot = 0; slot < kCategoryOrder.size(); ++slot) {
        auto& rows = buckets.at(slot);
        if (rows.empty()) continue;
        std::ranges::stable_sort(rows, [](const GroupedDeviceRow& a, const GroupedDeviceRow& b) {
            return a.canonicalName < b.canonicalName;
        });
        const DeviceCategory cat = kCategoryOrder.at(slot);
        out.push_back(DeviceGroup{
            .heading = std::string(displayDeviceCategory(cat)),
            .isUnboundDriver = false,
            .category = cat,
            .busHint = std::nullopt,
            .rows = std::move(rows),
        });
    }
    return out;
}

std::vector<DeviceGroup> groupByConnection(std::span<const Device> devices,
                                           const DeviceSnapshotIndex& index,
                                           std::string_view needle) {
    const std::size_t n = devices.size();
    std::vector<bool> visible(n, false);
    if (needle.empty()) {
        visible.assign(n, true);
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            if (index.fullHaystacks[i].find(needle) == std::string::npos) continue;
            // Mark matching device and all of its physical ancestors so the
            // connection path stays intact while filtering.
            std::optional<std::size_t> cur = i;
            while (cur.has_value() && !visible[*cur]) {
                visible[*cur] = true;
                cur = index.parentIndices[*cur];
            }
        }
    }

    static constexpr std::array<BusType, 5> kBusOrder = {
        BusType::Pci, BusType::Usb, BusType::Platform, BusType::Virtio, BusType::Other};
    std::array<std::vector<std::size_t>, kBusOrder.size()> rootBuckets;
    for (std::size_t i = 0; i < n; ++i) {
        if (!visible[i]) continue;
        const auto parentOpt = index.parentIndices[i];
        if (parentOpt.has_value() && visible[*parentOpt]) continue;  // appears under parent
        const auto it = std::ranges::find(kBusOrder, devices[i].bus);
        if (it == kBusOrder.end()) continue;
        const auto slot = static_cast<std::size_t>(std::distance(kBusOrder.begin(), it));
        rootBuckets.at(slot).push_back(i);
    }

    std::vector<DeviceGroup> out;
    for (std::size_t slot = 0; slot < kBusOrder.size(); ++slot) {
        auto& roots = rootBuckets.at(slot);
        if (roots.empty()) continue;
        std::ranges::stable_sort(roots, [&](std::size_t a, std::size_t b) {
            return index.canonicalNames[a] < index.canonicalNames[b];
        });

        std::vector<GroupedDeviceRow> rows;
        std::function<void(std::size_t, int, std::optional<std::size_t>)> emitSubtree =
            [&](std::size_t idx, int depth, std::optional<std::size_t> parentIdx) {
                rows.push_back(GroupedDeviceRow{
                    .deviceIndex = idx,
                    .canonicalName = index.canonicalNames[idx],
                    .rowLabel =
                        formatRowLabel(index.canonicalNames[idx], index.displayIdentities[idx]),
                    .depth = depth,
                    .parentDeviceIndex = parentIdx,
                });
                std::vector<std::size_t> children;
                for (const std::size_t child : index.childIndices[idx]) {
                    if (visible[child]) children.push_back(child);
                }
                std::ranges::stable_sort(children, [&](std::size_t a, std::size_t b) {
                    return index.canonicalNames[a] < index.canonicalNames[b];
                });
                for (const std::size_t child : children) emitSubtree(child, depth + 1, idx);
            };

        for (const std::size_t root : roots) emitSubtree(root, 0, std::nullopt);
        out.push_back(DeviceGroup{
            .heading = std::string(displayBus(kBusOrder.at(slot))),
            .isUnboundDriver = false,
            .category = DeviceCategory::Other,
            .busHint = kBusOrder.at(slot),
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
    std::unordered_map<std::string_view, std::size_t> nativeToIndex;
    nativeToIndex.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!devices[i].nativeId.empty()) nativeToIndex.emplace(devices[i].nativeId, i);
    }

    for (std::size_t i = 0; i < n; ++i) {
        const auto& parentOpt = devices[i].parent;
        if (parentOpt.has_value()) {
            if (parentOpt->value.empty()) continue;
            const auto it = idToIndex.find(parentOpt->value);
            if (it == idToIndex.end() || it->second == i) continue;  // ignore dangling/self links
            index.parentIndices[i] = it->second;
            continue;
        }
        // Fallback for Linux sysfs paths when parent was not explicitly set:
        // resolve the nearest enumerated ancestor directory by path prefix.
        std::string_view path = devices[i].nativeId;
        if (!path.starts_with("/sys/devices/")) continue;
        while (true) {
            const std::size_t slash = path.rfind('/');
            if (slash == std::string_view::npos || slash <= std::string_view("/sys/devices").size())
                break;
            path = path.substr(0, slash);
            if (const auto it = nativeToIndex.find(path);
                it != nativeToIndex.end() && it->second != i) {
                index.parentIndices[i] = it->second;
                break;
            }
        }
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
        case DeviceView::Type:
            return "Type";
        case DeviceView::Connection:
            return "Connection";
        case DeviceView::Driver:
            return "Driver";
    }
    return "Bus";
}

DeviceCategory classifyDeviceCategory(const Device& device) {
    if (device.boundDriver && !device.boundDriver->empty()) {
        if (const auto byDriver = categoryFromDriver(asciiLower(*device.boundDriver)))
            return *byDriver;
    }
    const std::string classKey(detailFieldKey(DetailField::Class));
    if (const auto it = device.properties.find(classKey); it != device.properties.end()) {
        if (const auto byClass = categoryFromClass(asciiLower(it->second))) return *byClass;
    }
    const std::string nameFolded = asciiLower(displayDeviceName(device) + " " + device.name);
    if (containsAny(nameFolded, {"radeon", "geforce", "graphics", "display", "vga", "gpu"}))
        return DeviceCategory::Display;
    if (containsAny(nameFolded,
                    {"nvme", "ssd", "sata", "ahci", "storage", "scsi", "mass storage", "mmc"}))
        return DeviceCategory::Storage;
    if (containsAny(nameFolded, {"wireless", "wi-fi", "wifi", "ethernet", "network", "bluetooth",
                                 "wlan", "802.11", "gigabit", "lan"}))
        return DeviceCategory::Network;
    if (containsAny(nameFolded,
                    {"audio", "sound", "microphone", "speaker", "headset", "hda", "coprocessor"}))
        return DeviceCategory::Audio;
    if (containsAny(nameFolded,
                    {"keyboard", "mouse", "touchpad", "trackpad", "hid", "camera", "webcam"}))
        return DeviceCategory::Input;
    if (containsAny(nameFolded, {"usb", "xhci", "ehci", "thunderbolt", "hub"}))
        return DeviceCategory::Usb;
    if (containsAny(nameFolded,
                    {"bridge", "fabric", "smbus", "lpc", "acpi", "platform", "root complex",
                     "iommu", "sensor", "crypto", "psp", "smu", "thermal", "battery", "fan",
                     "button", "rtc", "timer", "pci host"}))
        return DeviceCategory::System;
    if (device.bus == BusType::Usb) return DeviceCategory::Usb;
    if (device.bus == BusType::Platform) return DeviceCategory::System;
    return DeviceCategory::Other;
}

std::string_view displayDeviceCategory(DeviceCategory category) {
    switch (category) {
        case DeviceCategory::Display:
            return "Display & Graphics";
        case DeviceCategory::Storage:
            return "Storage";
        case DeviceCategory::Network:
            return "Network & Wireless";
        case DeviceCategory::Audio:
            return "Audio";
        case DeviceCategory::Usb:
            return "USB & Thunderbolt";
        case DeviceCategory::Input:
            return "Input & Camera";
        case DeviceCategory::System:
            return "System & Bridges";
        case DeviceCategory::Other:
            return "Other";
    }
    return "Other";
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
    switch (view) {
        case DeviceView::Bus:
            return groupByBus(devices, index, needle);
        case DeviceView::Type:
            return groupByType(devices, index, needle);
        case DeviceView::Connection:
            return groupByConnection(devices, index, needle);
        case DeviceView::Driver:
            return groupByDriver(devices, index, needle);
    }
    return groupByBus(devices, index, needle);
}

}  // namespace devmgr::core
