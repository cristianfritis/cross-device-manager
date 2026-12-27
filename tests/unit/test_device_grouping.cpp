#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "devmgr/core/device_grouping.hpp"
#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/models.hpp"

namespace devmgr::core {
namespace {

Device makeDevice(std::string id, BusType bus, std::string name,
                  std::optional<std::string> driver = std::nullopt,
                  std::optional<std::string> parent = std::nullopt, std::string nativeId = "",
                  std::string hardwareId = "", std::string vendorId = "",
                  std::string productId = "") {
    Device d;
    d.id = DeviceId{std::move(id)};
    d.bus = bus;
    d.name = std::move(name);
    d.boundDriver = std::move(driver);
    if (parent) d.parent = DeviceId{*parent};
    d.nativeId = std::move(nativeId);
    d.hardwareId = std::move(hardwareId);
    d.vendorId = std::move(vendorId);
    d.productId = std::move(productId);
    return d;
}

}  // namespace

TEST(DeviceGrouping, BusPreservesOrderExactLabelsAndEmptyIdentityWithoutSuffix) {
    const std::vector<Device> devices = {
        makeDevice("other-1", BusType::Other, "Custom Sensor"),
        makeDevice("virtio-1", BusType::Virtio, "Virtio NIC", "virtio_net", std::nullopt,
                   "/sys/devices/pci0000:00/virtio0"),
        makeDevice("plat-1", BusType::Platform, "ACPI Power"),
        makeDevice("usb-child", BusType::Usb, "HID Keyboard", "usbhid", "usb-parent",
                   "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0", "usb:v046DpC52Bd1201", "046d",
                   "c52b"),
        makeDevice("usb-parent", BusType::Usb, "Logitech Receiver", "usb", std::nullopt,
                   "/sys/devices/pci0000:00/usb1/1-1", "usb:v046DpC52B", "046d", "c52b"),
        makeDevice("pci-1", BusType::Pci, "AMD GPU", "amdgpu", std::nullopt,
                   "/sys/devices/pci0000:00/0000:03:00.0", "pci:v00001002d000073FF", "1002",
                   "73ff"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);
    const auto groups = groupDevices(devices, index, DeviceView::Bus, "");

    ASSERT_EQ(groups.size(), 5U);
    EXPECT_EQ(groups[0].heading, "PCI");
    EXPECT_EQ(groups[1].heading, "USB");
    EXPECT_EQ(groups[2].heading, "Platform");
    EXPECT_EQ(groups[3].heading, "Virtio");
    EXPECT_EQ(groups[4].heading, "Other");
    EXPECT_EQ(groupHeadingRow(groups[0].heading), "── PCI ──");
    EXPECT_EQ(displayDeviceView(DeviceView::Bus), "Bus");
    EXPECT_EQ(displayDeviceView(DeviceView::Driver), "Driver");
    EXPECT_EQ(noDevicesMatchText("foo"), "No devices match \"foo\"");

    // Empty display identity adds no parentheses or trailing spaces.
    ASSERT_EQ(groups[2].rows.size(), 1U);
    EXPECT_EQ(groups[2].rows[0].rowLabel, "ACPI Power");
    ASSERT_EQ(groups[4].rows.size(), 1U);
    EXPECT_EQ(groups[4].rows[0].rowLabel, "Custom Sensor");

    // Bus keeps both USB parent and child, sorted by canonical name, with NO parent suffix.
    ASSERT_EQ(groups[1].rows.size(), 2U);
    EXPECT_EQ(groups[1].rows[0].canonicalName, "HID Keyboard");
    EXPECT_EQ(groups[1].rows[0].rowLabel, "HID Keyboard  (046d:c52b · 1-1:1.0)");
    EXPECT_EQ(groups[1].rows[1].canonicalName, "Logitech Receiver");
    EXPECT_EQ(groups[1].rows[1].rowLabel, "Logitech Receiver  (046d:c52b · 1-1)");
}

TEST(DeviceGrouping, SearchMatchesOldAndNewFieldsCaseInsensitively) {
    const std::vector<Device> devices = {
        makeDevice("p1", BusType::Pci, "NVMe Controller", "nvme", std::nullopt,
                   "/sys/devices/pci0000:00/0000:01:00.0", "pci:v0000144Dd0000A808", "144d",
                   "a808"),
        makeDevice("w1", BusType::Usb, "Webcam", "usbvideo", std::nullopt,
                   "USB\\VID_046D&PID_0825\\6&1234", "USB\\VID_046D&PID_0825&REV_0010", "046d",
                   "0825"),
        makeDevice("u-none", BusType::Platform, "Plain Device"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);

    // Existing facts: canonical name, VID:PID, bus enum name.
    EXPECT_EQ(filterDeviceIndices(index, "NVME CONTROLLER"), std::vector<std::size_t>({0}));
    EXPECT_EQ(filterDeviceIndices(index, "144D:A808"), std::vector<std::size_t>({0}));
    EXPECT_EQ(filterDeviceIndices(index, "USB"), std::vector<std::size_t>({1}));

    // New facts: Linux modalias, bound driver, sysfs path, Windows hardware ID & instance ID.
    EXPECT_EQ(filterDeviceIndices(index, "v0000144d"), std::vector<std::size_t>({0}));
    EXPECT_EQ(filterDeviceIndices(index, "USBVIDEO"), std::vector<std::size_t>({1}));
    EXPECT_EQ(filterDeviceIndices(index, "0000:01:00.0"), std::vector<std::size_t>({0}));
    EXPECT_EQ(filterDeviceIndices(index, "REV_0010"), std::vector<std::size_t>({1}));
    EXPECT_EQ(filterDeviceIndices(index, "6&1234"), std::vector<std::size_t>({1}));

    // Missing facts add no placeholder search terms ("No driver" must NOT match unbound).
    EXPECT_TRUE(filterDeviceIndices(index, "No driver").empty());
    EXPECT_TRUE(filterDeviceIndices(index, "(none)").empty());
    // Search must not depend on rendered group heading decoration.
    EXPECT_TRUE(filterDeviceIndices(index, "──").empty());
}

TEST(DeviceGrouping, DriverOmitsGenericUsbParentUnfilteredAndSuffixesQualifyingChild) {
    const std::vector<Device> devices = {
        makeDevice("parent-lin", BusType::Usb, "Logitech Unifying", "USB", std::nullopt,
                   "/sys/devices/pci0000:00/usb1/1-1", "usb:v046DpC52B", "046d", "c52b"),
        makeDevice("child-lin", BusType::Usb, "HID Receiver", "usbhid", "parent-lin",
                   "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0", "usb:v046DpC52Bic03", "046d",
                   "c52b"),
        makeDevice("parent-win", BusType::Usb, "Dock Composite", "USBCCGP", std::nullopt,
                   "USB\\VID_17EF&PID_3060\\1", "USB\\VID_17EF&PID_3060", "17ef", "3060"),
        makeDevice("child-win", BusType::Usb, "USB Audio", std::nullopt, "parent-win",
                   "USB\\VID_17EF&PID_3060&MI_00\\2", "USB\\VID_17EF&PID_3060&MI_00", "17ef",
                   "3060"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);
    const auto groups = groupDevices(devices, index, DeviceView::Driver, "");

    ASSERT_EQ(groups.size(), 2U);
    EXPECT_EQ(groups[0].heading, "usbhid");
    EXPECT_FALSE(groups[0].isUnboundDriver);
    ASSERT_EQ(groups[0].rows.size(), 1U);
    EXPECT_EQ(groups[0].rows[0].deviceIndex, 1U);
    EXPECT_EQ(groups[0].rows[0].canonicalName, "HID Receiver");
    EXPECT_EQ(groups[0].rows[0].rowLabel,
              "HID Receiver — Logitech Unifying  (046d:c52b · 1-1:1.0)");

    EXPECT_EQ(groups[1].heading, "No driver");
    EXPECT_TRUE(groups[1].isUnboundDriver);
    ASSERT_EQ(groups[1].rows.size(), 1U);
    EXPECT_EQ(groups[1].rows[0].deviceIndex, 3U);
    EXPECT_EQ(groups[1].rows[0].canonicalName, "USB Audio");
    EXPECT_EQ(groups[1].rows[0].rowLabel, "USB Audio — Dock Composite  (17ef:3060 · 2)");
}

TEST(DeviceGrouping, FilteredDriverRetainsParentOnParentOnlyQueryAndOmitsWhenChildMatches) {
    const std::vector<Device> devices = {
        makeDevice("parent", BusType::Usb, "Composite Headset", "usb", std::nullopt,
                   "/sys/devices/pci0000:00/usb1/1-1", "usb:v1234p5678PARENTONLY", "1234", "5678"),
        makeDevice("child", BusType::Usb, "Audio Interface", "snd-usb-audio", "parent",
                   "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0", "usb:v1234p5678CHILD", "1234",
                   "5678"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);

    // 1. Parent-only modalias matches ONLY the parent: Bus and Driver BOTH show the parent!
    const auto busParentOnly = groupDevices(devices, index, DeviceView::Bus, "PARENTONLY");
    ASSERT_EQ(busParentOnly.size(), 1U);
    ASSERT_EQ(busParentOnly[0].rows.size(), 1U);
    EXPECT_EQ(busParentOnly[0].rows[0].deviceIndex, 0U);
    EXPECT_EQ(busParentOnly[0].rows[0].rowLabel, "Composite Headset  (1234:5678 · 1-1)");

    const auto drvParentOnly = groupDevices(devices, index, DeviceView::Driver, "PARENTONLY");
    ASSERT_EQ(drvParentOnly.size(), 1U);
    EXPECT_EQ(drvParentOnly[0].heading, "usb");
    ASSERT_EQ(drvParentOnly[0].rows.size(), 1U);
    EXPECT_EQ(drvParentOnly[0].rows[0].deviceIndex, 0U);
    EXPECT_EQ(drvParentOnly[0].rows[0].rowLabel, "Composite Headset  (1234:5678 · 1-1)");

    // 2. Query by parent's canonical name matches child in BOTH views; Bus shows both, Driver
    // omits parent and shows suffixed child.
    const auto busByParentName = groupDevices(devices, index, DeviceView::Bus, "Composite Headset");
    ASSERT_EQ(busByParentName.size(), 1U);
    ASSERT_EQ(busByParentName[0].rows.size(), 2U);

    const auto drvByParentName =
        groupDevices(devices, index, DeviceView::Driver, "Composite Headset");
    ASSERT_EQ(drvByParentName.size(), 1U);
    EXPECT_EQ(drvByParentName[0].heading, "snd-usb-audio");
    ASSERT_EQ(drvByParentName[0].rows.size(), 1U);
    EXPECT_EQ(drvByParentName[0].rows[0].deviceIndex, 1U);
    EXPECT_EQ(drvByParentName[0].rows[0].rowLabel,
              "Audio Interface — Composite Headset  (1234:5678 · 1-1:1.0)");

    // 3. Filter matching neither parent nor child yields empty groups.
    EXPECT_TRUE(groupDevices(devices, index, DeviceView::Driver, "no-such-hardware").empty());
}

TEST(DeviceGrouping, NestedEligibleParentsResolveVisibilityChildrenFirstUsingDirectParentMatch) {
    const std::vector<Device> devices = {
        makeDevice("hub", BusType::Usb, "Root Hub Alpha", "usb", std::nullopt,
                   "/sys/devices/usb1/1-0", "usb:HUBONLY"),
        makeDevice("mid", BusType::Usb, "Mid Composite", "usb", "hub", "/sys/devices/usb1/1-1",
                   "usb:MIDONLY"),
        makeDevice("leaf", BusType::Usb, "Leaf Storage", "usb-storage", "mid",
                   "/sys/devices/usb1/1-1/1-1:1.0", "usb:LEAFONLY"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);

    // Unfiltered Driver omits both eligible parents (hub and mid) and shows leaf with mid's name.
    const auto unfiltered = groupDevices(devices, index, DeviceView::Driver, "");
    ASSERT_EQ(unfiltered.size(), 1U);
    EXPECT_EQ(unfiltered[0].heading, "usb-storage");
    ASSERT_EQ(unfiltered[0].rows.size(), 1U);
    EXPECT_EQ(unfiltered[0].rows[0].deviceIndex, 2U);
    EXPECT_EQ(unfiltered[0].rows[0].rowLabel, "Leaf Storage — Mid Composite  (1-1:1.0)");

    // Filter matching ONLY hub's own name: mid inherits hub's name in Bus, but direct parent
    // matching for mid uses mid's OWN fields (not inherited hub name), so mid is NOT retained in
    // Driver while hub IS retained because its own name matched and no direct child is visible!
    const auto drvHub = groupDevices(devices, index, DeviceView::Driver, "Root Hub Alpha");
    ASSERT_EQ(drvHub.size(), 1U);
    EXPECT_EQ(drvHub[0].heading, "usb");
    ASSERT_EQ(drvHub[0].rows.size(), 1U);
    EXPECT_EQ(drvHub[0].rows[0].deviceIndex, 0U);

    // Filter matching ONLY mid's modalias: leaf does not match -> mid stays visible -> hub is
    // omitted because its direct child mid IS visible! And mid gets hub's parent suffix because
    // hub is omitted!
    const auto drvMid = groupDevices(devices, index, DeviceView::Driver, "MIDONLY");
    ASSERT_EQ(drvMid.size(), 1U);
    EXPECT_EQ(drvMid[0].heading, "usb");
    ASSERT_EQ(drvMid[0].rows.size(), 1U);
    EXPECT_EQ(drvMid[0].rows[0].deviceIndex, 1U);
    EXPECT_EQ(drvMid[0].rows[0].rowLabel, "Mid Composite — Root Hub Alpha  (1-1)");
}

TEST(DeviceGrouping, ChildlessDeauthorizedMalformedAndNegativeSuffixCasesAreBounded) {
    Device deauth = makeDevice("deauth", BusType::Usb, "Deauthorized Stick", "usb", std::nullopt,
                               "/sys/devices/usb1/1-9");
    deauth.status = DeviceStatus::Disabled;

    const std::vector<Device> devices = {
        // Legitimate childless generic USB device & deauthorized device: NEVER omitted.
        makeDevice("childless", BusType::Usb, "Standalone Hub", "usb", std::nullopt,
                   "/sys/devices/usb1/1-8"),
        deauth,
        // Dangling parent: no suffix, no parent-name search.
        makeDevice("orphan", BusType::Usb, "Orphan Interface", "usbhid", "missing-parent",
                   "/sys/devices/usb1/1-2/1-2:1.0"),
        // Self-link: NOT an eligible parent.
        makeDevice("self", BusType::Usb, "Self Linked", "usb", "self", "/sys/devices/usb1/1-3"),
        // 2-cycle: cyclic links are unusable -> neither omitted, neither suffixed.
        makeDevice("cyc-a", BusType::Usb, "Cycle A", "usb", "cyc-b", "/sys/devices/usb1/1-4"),
        makeDevice("cyc-b", BusType::Usb, "Cycle B", "usb", "cyc-a", "/sys/devices/usb1/1-5"),
        // Non-USB child (PCI) pointing to a generic USB parent: no parent-name search, no suffix.
        makeDevice("usb-p", BusType::Usb, "Parent Name Unique", "usb", std::nullopt,
                   "/sys/devices/usb1/1-6"),
        makeDevice("pci-child", BusType::Pci, "PCI Child", "e1000e", "usb-p",
                   "/sys/devices/pci0000:00/0000:02:00.0"),
        // Same-name USB child: parent omitted, child gets NO duplicate suffix.
        makeDevice("same-p", BusType::Usb, "Identical Name", "usb", std::nullopt,
                   "/sys/devices/usb1/1-7"),
        makeDevice("same-c", BusType::Usb, "Identical Name", "usbhid", "same-p",
                   "/sys/devices/usb1/1-7/1-7:1.0"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);

    // PCI child must NOT inherit USB parent's name in search.
    const auto parentNameMatches = filterDeviceIndices(index, "Parent Name Unique");
    EXPECT_EQ(parentNameMatches, std::vector<std::size_t>({6}));

    const auto groups = groupDevices(devices, index, DeviceView::Driver, "");
    // Find rows by deviceIndex.
    std::vector<std::size_t> visibleIndices;
    std::string pciChildLabel;
    std::string sameChildLabel;
    std::string orphanLabel;
    for (const auto& g : groups) {
        for (const auto& r : g.rows) {
            visibleIndices.push_back(r.deviceIndex);
            if (r.deviceIndex == 7U) pciChildLabel = r.rowLabel;
            if (r.deviceIndex == 9U) sameChildLabel = r.rowLabel;
            if (r.deviceIndex == 2U) orphanLabel = r.rowLabel;
        }
    }

    // childless (0), deauth (1), orphan (2), self (3), cyc-a (4), cyc-b (5), pci-child (7),
    // same-c (9) must be visible; usb-p (6) and same-p (8) omitted.
    EXPECT_NE(std::ranges::find(visibleIndices, 0U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 1U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 2U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 3U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 4U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 5U), visibleIndices.end());
    EXPECT_EQ(std::ranges::find(visibleIndices, 6U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 7U), visibleIndices.end());
    EXPECT_EQ(std::ranges::find(visibleIndices, 8U), visibleIndices.end());
    EXPECT_NE(std::ranges::find(visibleIndices, 9U), visibleIndices.end());

    // None of PCI child, same-name child, or orphan gets a " — " suffix.
    EXPECT_EQ(pciChildLabel.find(" — "), std::string::npos) << pciChildLabel;
    EXPECT_EQ(sameChildLabel.find(" — "), std::string::npos) << sameChildLabel;
    EXPECT_EQ(orphanLabel.find(" — "), std::string::npos) << orphanLabel;
}

TEST(DeviceGrouping, DriverGroupsSortCaseFoldedWithByteTieBreakAndSeparateLiteralNoDriver) {
    const std::vector<Device> devices = {
        makeDevice("d-empty", BusType::Pci, "Empty Driver Dev", std::string("")),
        makeDevice("d-absent", BusType::Pci, "Absent Driver Dev", std::nullopt),
        makeDevice("d-lit", BusType::Pci, "Literal Driver Dev", std::string("No driver")),
        makeDevice("d-lower", BusType::Pci, "Lower Alpha Dev", std::string("alpha")),
        makeDevice("d-upper", BusType::Pci, "Upper Alpha Dev", std::string("Alpha")),
    };
    const auto index = buildDeviceSnapshotIndex(devices);
    const auto groups = groupDevices(devices, index, DeviceView::Driver, "");

    ASSERT_EQ(groups.size(), 4U);
    EXPECT_EQ(groups[0].heading, "Alpha");
    EXPECT_FALSE(groups[0].isUnboundDriver);
    EXPECT_EQ(groups[1].heading, "alpha");
    EXPECT_FALSE(groups[1].isUnboundDriver);
    EXPECT_EQ(groups[2].heading, "No driver");
    EXPECT_FALSE(groups[2].isUnboundDriver);
    ASSERT_EQ(groups[2].rows.size(), 1U);
    EXPECT_EQ(groups[2].rows[0].canonicalName, "Literal Driver Dev");

    EXPECT_EQ(groups[3].heading, "No driver");
    EXPECT_TRUE(groups[3].isUnboundDriver);
    ASSERT_EQ(groups[3].rows.size(), 2U);
    EXPECT_EQ(groups[3].rows[0].canonicalName, "Absent Driver Dev");
    EXPECT_EQ(groups[3].rows[1].canonicalName, "Empty Driver Dev");
}

TEST(DeviceGrouping, TypeViewClassifiesDevicesIntoFunctionalCategories) {
    const std::vector<Device> devices = {
        makeDevice("gpu-1", BusType::Pci, "AMD Radeon Graphics", "amdgpu"),
        makeDevice("nvme-1", BusType::Pci, "Samsung NVMe SSD", "nvme"),
        makeDevice("nic-1", BusType::Pci, "Intel Wi-Fi 6E", "iwlwifi"),
        makeDevice("snd-1", BusType::Pci, "HD Audio Controller", "snd_hda_intel"),
        makeDevice("hid-1", BusType::Usb, "HID Keyboard", "usbhid"),
        makeDevice("hub-1", BusType::Usb, "xHCI Root Hub", "hub"),
        makeDevice("br-1", BusType::Pci, "PCIe Root Bridge", "pcieport"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);
    const auto groups = groupDevices(devices, index, DeviceView::Type, "");

    std::vector<std::string> headings;
    for (const auto& g : groups) headings.push_back(g.heading);
    EXPECT_EQ(headings, (std::vector<std::string>{
                            "Display & Graphics", "Storage", "Network & Wireless", "Audio",
                            "USB & Thunderbolt", "Input & Camera", "System & Bridges"}));
    EXPECT_EQ(displayDeviceView(DeviceView::Type), "Type");
    EXPECT_EQ(displayDeviceView(DeviceView::Connection), "Connection");
}

TEST(DeviceGrouping, ConnectionViewBuildsHierarchyAndPreservesAncestorsOnFilter) {
    const std::vector<Device> devices = {
        makeDevice("root-1", BusType::Pci, "PCIe Root Port", "pcieport", std::nullopt,
                   "/sys/devices/pci0000:00/0000:00:08.1"),
        makeDevice("xhci-1", BusType::Pci, "USB xHCI Controller", "xhci_hcd", "root-1",
                   "/sys/devices/pci0000:00/0000:00:08.1/0000:c1:00.3"),
        makeDevice("mouse-1", BusType::Usb, "Logitech Mouse", "usbhid", "xhci-1",
                   "/sys/devices/pci0000:00/0000:00:08.1/0000:c1:00.3/usb1/1-1"),
        makeDevice("gpu-1", BusType::Pci, "AMD GPU", "amdgpu", std::nullopt,
                   "/sys/devices/pci0000:00/0000:03:00.0"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);

    const auto all = groupDevices(devices, index, DeviceView::Connection, "");
    ASSERT_EQ(all.size(), 1U);  // both root trees live under PCI
    EXPECT_EQ(all[0].heading, "PCI");
    ASSERT_EQ(all[0].rows.size(), 4U);
    // Depth checks: AMD GPU (0), PCIe Root Port (0) -> USB xHCI Controller (1) -> Logitech Mouse
    // (2)
    auto findDepth = [&](std::size_t devIdx) -> int {
        for (const auto& r : all[0].rows)
            if (r.deviceIndex == devIdx) return r.depth;
        return -1;
    };
    EXPECT_EQ(findDepth(3), 0);
    EXPECT_EQ(findDepth(0), 0);
    EXPECT_EQ(findDepth(1), 1);
    EXPECT_EQ(findDepth(2), 2);

    // Filtering for the leaf retains its ancestor chain so the tree stays connected.
    const auto filtered = groupDevices(devices, index, DeviceView::Connection, "Logitech Mouse");
    ASSERT_EQ(filtered.size(), 1U);
    ASSERT_EQ(filtered[0].rows.size(), 3U);
    EXPECT_EQ(filtered[0].rows[0].deviceIndex, 0U);
    EXPECT_EQ(filtered[0].rows[0].depth, 0);
    EXPECT_EQ(filtered[0].rows[1].deviceIndex, 1U);
    EXPECT_EQ(filtered[0].rows[1].depth, 1);
    EXPECT_EQ(filtered[0].rows[2].deviceIndex, 2U);
    EXPECT_EQ(filtered[0].rows[2].depth, 2);
}

TEST(DeviceGrouping, ConnectionViewFallsBackToSysfsPathAncestorWhenParentAbsent) {
    const std::vector<Device> devices = {
        makeDevice("pci-xhci", BusType::Pci, "xHCI Host", "xhci_hcd", std::nullopt,
                   "/sys/devices/pci0000:00/0000:00:14.0"),
        makeDevice("usb-dev", BusType::Usb, "USB Camera", "uvcvideo", std::nullopt,
                   "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3:1.0"),
    };
    const auto index = buildDeviceSnapshotIndex(devices);
    const auto groups = groupDevices(devices, index, DeviceView::Connection, "");
    ASSERT_EQ(groups.size(), 1U);
    ASSERT_EQ(groups[0].rows.size(), 2U);
    EXPECT_EQ(groups[0].rows[0].deviceIndex, 0U);
    EXPECT_EQ(groups[0].rows[0].depth, 0);
    EXPECT_EQ(groups[0].rows[1].deviceIndex, 1U);
    EXPECT_EQ(groups[0].rows[1].depth, 1);
}

}  // namespace devmgr::core
