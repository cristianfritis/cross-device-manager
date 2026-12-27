#include <gtest/gtest.h>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/pal/hotplug_event.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_pal.hpp"
#include "fakes/fake_privileged_channel.hpp"
#include "fakes/inline_ui_dispatcher.hpp"

using namespace devmgr;

namespace {
core::Device dev(std::string id, core::BusType bus, std::string name) {
    core::Device d;
    d.id = core::DeviceId{std::move(id)};
    d.bus = bus;
    d.name = std::move(name);
    d.status = core::DeviceStatus::Active;
    return d;
}

struct Fixture {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler{2};
    test::FakePal pal;
    app::DeviceService svc{bus};
    test::InlineUiDispatcher dispatcher;
    app::ApplicationFacade facade{pal, scheduler, bus, svc};
};
}  // namespace

TEST(DeviceListVmTest, RowsGroupedByBusAfterRefresh) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    f.pal.seedDevice(dev("p1", core::BusType::Pci, "GPU"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);

    f.facade.refresh().wait();  // InlineUiDispatcher applies the rebuild synchronously

    // PCI group precedes USB group; group headers present.
    const auto& rows = vm.rowsRef();
    ASSERT_GE(rows.size(), 4u);  // 2 headers + 2 devices
    auto idxPci = -1, idxUsb = -1, idxGpu = -1, idxMouse = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        if (rows[i].find("PCI") != std::string::npos) idxPci = i;
        if (rows[i].find("USB") != std::string::npos) idxUsb = i;
        if (rows[i].find("GPU") != std::string::npos) idxGpu = i;
        if (rows[i].find("Mouse") != std::string::npos) idxMouse = i;
    }
    EXPECT_LT(idxPci, idxUsb);
    EXPECT_LT(idxGpu, idxMouse);
}

// Bus group headers render through the shared core::displayBus() casing
// (beta-06 task 3.6): acronyms upper-cased, proper nouns title-cased — not the
// old blanket toUpper() that printed "── PLATFORM ──".
TEST(DeviceListVmTest, BusHeadersUseSharedDisplayCasing) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    f.pal.seedDevice(dev("pl1", core::BusType::Platform, "Fan"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    const auto& rows = vm.rowsRef();
    bool usbHeader = false, platformHeader = false;
    for (const auto& r : rows) {
        if (r == "── USB (1) ──") usbHeader = true;
        if (r == "── Platform (1) ──") platformHeader = true;
        EXPECT_EQ(r.find("PLATFORM"), std::string::npos);  // never blanket upper-cased
    }
    EXPECT_TRUE(usbHeader);
    EXPECT_TRUE(platformHeader);
}

TEST(DeviceListVmTest, FilterNarrowsCaseInsensitivelyAndClampsSelection) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Logitech Mouse"));
    f.pal.seedDevice(dev("p1", core::BusType::Pci, "NVIDIA GPU"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    vm.selectedRef() = static_cast<int>(vm.rowsRef().size()) - 1;
    vm.setFilter("mouse");  // case-insensitive

    bool anyGpu = false;
    bool anyMouse = false;
    for (const auto& r : vm.rowsRef()) {
        if (r.find("GPU") != std::string::npos) anyGpu = true;
        if (r.find("Mouse") != std::string::npos) anyMouse = true;
    }
    EXPECT_FALSE(anyGpu);
    EXPECT_TRUE(anyMouse);  // the matched device must survive — guards a reject-everything filter
    EXPECT_LT(vm.selectedRef(), static_cast<int>(vm.rowsRef().size()));  // clamped
    EXPECT_GE(vm.selectedRef(), 0);
}

TEST(DeviceListVmTest, SelectedDeviceIdMapsRowsAndIsNulloptOnHeader) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    // Header row (index 0) → nullopt; the device row → its id.
    vm.selectedRef() = 0;
    EXPECT_FALSE(vm.selectedDeviceId().has_value());
    for (int i = 0; i < static_cast<int>(vm.rowsRef().size()); ++i) {
        vm.selectedRef() = i;
        if (vm.rowsRef()[i].find("Mouse") != std::string::npos) {
            ASSERT_TRUE(vm.selectedDeviceId().has_value());
            EXPECT_EQ(vm.selectedDeviceId()->value, "u1");
        }
    }
}

TEST(DeviceListVmTest, PreservesSelectionByDeviceIdAcrossRebuild) {
    Fixture f;
    // Two USB devices; names chosen so inserting "Alpha" later shifts row order.
    f.pal.seedDevice(dev("dev-beta", core::BusType::Usb, "Beta"));

    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);

    f.facade.refresh().wait();  // publishes Added; InlineUiDispatcher rebuilds synchronously

    // Select "Beta" by finding its row.
    auto rowOf = [&](const char* id) {
        for (int i = 0; std::cmp_less(i, vm.rowsRef().size()); ++i) {
            vm.selectedRef() = i;
            auto sel = vm.selectedDeviceId();
            if (sel && sel->value == id) return i;
        }
        return -1;
    };
    const int betaRow = rowOf("dev-beta");
    ASSERT_GE(betaRow, 0);
    vm.selectedRef() = betaRow;

    // A new device "Alpha" appears and sorts before "Beta", shifting indices.
    core::Device alpha;
    alpha.id = core::DeviceId{"dev-alpha"};
    alpha.name = "Alpha";
    alpha.bus = core::BusType::Usb;
    alpha.status = core::DeviceStatus::Active;
    f.svc.applyDelta(
        pal::HotplugEvent{.action = pal::HotplugEvent::Action::Added, .device = alpha});

    // Selection must still resolve to Beta, not whatever now sits at the old index.
    auto sel = vm.selectedDeviceId();
    ASSERT_TRUE(sel.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    EXPECT_EQ(sel->value, "dev-beta");
}

TEST(DeviceListVmTest, IsHeaderDistinguishesHeaderAndDeviceRows) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    ASSERT_EQ(vm.rowsRef().size(), 2u);  // one USB header + one device
    int headers = 0;
    int devices = 0;
    for (int i = 0; std::cmp_less(i, vm.rowsRef().size()); ++i) {
        vm.selectedRef() = i;
        if (vm.isHeader(i)) {
            ++headers;
            EXPECT_FALSE(vm.selectedDeviceId().has_value());  // header ⇔ no DeviceId
        } else {
            ++devices;
            EXPECT_TRUE(vm.selectedDeviceId().has_value());
        }
    }
    EXPECT_EQ(headers, 1);
    EXPECT_EQ(devices, 1);
    EXPECT_FALSE(vm.isHeader(-1));  // out of range is never a header
    EXPECT_FALSE(vm.isHeader(9999));
}

TEST(DeviceListVmTest, RebuildHooksBracketDeltaAndFilterRebuilds) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    std::vector<std::string> log;
    vm.setRebuildHooks([&] { log.emplace_back("before"); }, [&] { log.emplace_back("after"); });

    f.facade.refresh().wait();  // one Added event → one rebuild (InlineUiDispatcher: synchronous)
    ASSERT_EQ(log.size(), 2u);
    EXPECT_EQ(log[0], "before");
    EXPECT_EQ(log[1], "after");

    vm.setFilter("mouse");  // filter path calls rebuild() directly — must also be bracketed
    ASSERT_EQ(log.size(), 4u);
    EXPECT_EQ(log[2], "before");
    EXPECT_EQ(log[3], "after");

    vm.setRebuildHooks({}, {});  // cleared hooks: rebuild must not crash and log stays frozen
    vm.setFilter("");
    EXPECT_EQ(log.size(), 4u);
}

TEST(DeviceListVmTest, StatusForRowMapsDeviceRowsAndNulloptOnHeaders) {
    Fixture f;
    auto mouse = dev("u1", core::BusType::Usb, "Mouse");
    mouse.status = core::DeviceStatus::Disabled;
    auto gpu = dev("p1", core::BusType::Pci, "GPU");
    gpu.status = core::DeviceStatus::Error;
    f.pal.seedDevice(mouse);
    f.pal.seedDevice(gpu);
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    // Header rows carry no status; device rows carry the Device's own status.
    for (int i = 0; std::cmp_less(i, vm.rowsRef().size()); ++i) {
        if (vm.isHeader(i)) {
            EXPECT_FALSE(vm.statusForRow(i).has_value());
        } else {
            EXPECT_TRUE(vm.statusForRow(i).has_value());
        }
    }
    auto statusOfNamed = [&](const char* needle) -> std::optional<core::DeviceStatus> {
        for (int i = 0; std::cmp_less(i, vm.rowsRef().size()); ++i)
            if (vm.rowsRef()[i].find(needle) != std::string::npos) return vm.statusForRow(i);
        return std::nullopt;
    };
    EXPECT_EQ(statusOfNamed("Mouse"), core::DeviceStatus::Disabled);
    EXPECT_EQ(statusOfNamed("GPU"), core::DeviceStatus::Error);

    EXPECT_FALSE(vm.statusForRow(-1).has_value());  // out of range is never a status
    EXPECT_FALSE(vm.statusForRow(9999).has_value());
}

TEST(DeviceListVmTest, StatusForRowNulloptOnEmptyPlaceholderAndStaysAlignedUnderFilter) {
    Fixture f;
    auto mouse = dev("u1", core::BusType::Usb, "Logitech Mouse");
    mouse.status = core::DeviceStatus::Active;
    auto gpu = dev("p1", core::BusType::Pci, "NVIDIA GPU");
    gpu.status = core::DeviceStatus::Transitioning;
    f.pal.seedDevice(mouse);
    f.pal.seedDevice(gpu);
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    // Filter to the mouse: rowStatus_ must stay aligned with the shrunk rows_.
    vm.setFilter("mouse");
    std::optional<core::DeviceStatus> mouseStatus;
    for (int i = 0; std::cmp_less(i, vm.rowsRef().size()); ++i) {
        if (vm.rowsRef()[i].find("Mouse") != std::string::npos) mouseStatus = vm.statusForRow(i);
        EXPECT_EQ(vm.rowsRef()[i].find("GPU"), std::string::npos);
    }
    EXPECT_EQ(mouseStatus, core::DeviceStatus::Active);

    // Filter matches nothing → single "(no devices)" placeholder, no status.
    vm.setFilter("zzz-nonexistent");
    ASSERT_EQ(vm.rowsRef().size(), 1u);
    EXPECT_FALSE(vm.statusForRow(0).has_value());
}

// ---- devmgrd availability on the Devices view (§13) -------------------------
//
// The rows here come from sysfs and survive a dead daemon; the disabled-state
// overlay and every verb do not. So this view carries the note, and its
// empty-result string answers to the same withhold rule as every other view.

namespace {
// Fixture with a scriptable privileged channel — the base Fixture deliberately
// has none, which is the "built without the seam" path, not an outage.
struct ChannelFixture {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler{2};
    test::FakePal pal;
    app::DeviceService svc{bus};
    test::InlineUiDispatcher dispatcher;
    test::FakePrivilegedChannel channel;
    app::ApplicationFacade facade{pal, scheduler, bus, svc, &channel};

    void failOverlay() {
        channel.disabledEntries =
            core::makeError(core::Error::Code::Io, "helper devmgrd is not available");
    }
};
}  // namespace

TEST(DeviceListVmAvailability, UnreachableDaemonWithholdsEmptyResultString) {
    ChannelFixture f;
    f.failOverlay();  // no devices seeded either: the view has nothing to show
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();
    vm.rebuild();

    for (const auto& row : vm.rowsRef()) EXPECT_EQ(row, "");  // no rows at all
    EXPECT_TRUE(vm.rowsRef().empty());
    // ...and the sentence explains the empty region instead of an empty claim.
    EXPECT_EQ(vm.banner(), core::unavailabilityText(core::BackendId::Devmgrd,
                                                    core::UnavailabilityKind::Unreachable));
    ASSERT_EQ(vm.availabilityNotes().size(), 1U);
    EXPECT_EQ(vm.availabilityNotes()[0].role, app::StatusSeverity::Warning);
}

TEST(DeviceListVmAvailability, HealthyDaemonWithNoDevicesStillClaimsEmpty) {
    ChannelFixture f;
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();
    vm.rebuild();

    ASSERT_EQ(vm.rowsRef().size(), 1U);
    EXPECT_EQ(vm.rowsRef()[0], "(no devices)");  // the query ran and found nothing
    EXPECT_TRUE(vm.availabilityNotes().empty());
    EXPECT_EQ(vm.banner(), "");
}

TEST(DeviceListVmAvailability, DaemonRowsSurviveAnOutage) {
    ChannelFixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();
    f.failOverlay();
    f.facade.refresh().wait();
    vm.rebuild();

    // Reads remain usable: the device is still listed, with the note beside it.
    const auto& rows = vm.rowsRef();
    EXPECT_TRUE(std::ranges::any_of(
        rows, [](const std::string& r) { return r.find("Mouse") != std::string::npos; }));
    EXPECT_EQ(vm.availabilityNotes().size(), 1U);
}

// The availability note must track reality, not the last time someone looked:
// down, up, down again has to produce the note twice (misread-catalog #19 —
// a note that clears and never returns reads exactly like a correct one).
TEST(DeviceListVmAvailability, NoteReturnsAfterRecoveryAndASecondOutage) {
    ChannelFixture f;
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);

    f.failOverlay();
    f.facade.refresh().wait();
    EXPECT_EQ(vm.availabilityNotes().size(), 1U);

    f.channel.disabledEntries = std::vector<core::DisabledDeviceEntry>{};
    f.facade.refresh().wait();
    EXPECT_TRUE(vm.availabilityNotes().empty());

    f.failOverlay();
    f.facade.refresh().wait();
    EXPECT_EQ(vm.availabilityNotes().size(), 1U) << "poll is dead: the note never came back";
}

// ---- Checkpoint 2: Driver view, selection fallback & collection feedback ----

TEST(DeviceListVmViews, DefaultBusRoundTripKeepsFilterAndCanonicalName) {
    Fixture f;
    auto parent = dev("usb-p", core::BusType::Usb, "Logitech Unifying");
    parent.boundDriver = "usb";
    parent.nativeId = "/sys/devices/pci0000:00/usb1/1-1";
    parent.vendorId = "046d";
    parent.productId = "c52b";
    auto child = dev("usb-c", core::BusType::Usb, "HID Receiver");
    child.boundDriver = "usbhid";
    child.parent = core::DeviceId{"usb-p"};
    child.nativeId = "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0";
    child.hardwareId = "usb:v046DpC52Bic03";
    child.vendorId = "046d";
    child.productId = "c52b";

    f.pal.seedDevice(parent);
    f.pal.seedDevice(child);
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    EXPECT_EQ(vm.view(), core::DeviceView::Bus);
    const auto busRowsBefore = vm.rowsRef();

    // Switch to Driver: parent omitted, child under usbhid with suffix, canonical name unchanged.
    vm.setFilter("usbhid");
    vm.setView(core::DeviceView::Driver);
    EXPECT_EQ(vm.view(), core::DeviceView::Driver);
    EXPECT_EQ(vm.filter(), "usbhid");
    ASSERT_EQ(vm.rowsRef().size(), 2U);
    EXPECT_EQ(vm.rowsRef()[0], "── usbhid (1) ──");
    EXPECT_TRUE(vm.isHeader(0));
    EXPECT_FALSE(vm.isMessage(0));
    EXPECT_EQ(vm.rowsRef()[1], "  HID Receiver — Logitech Unifying  (046d:c52b · 1-1:1.0)");
    EXPECT_FALSE(vm.isHeader(1));
    EXPECT_FALSE(vm.isMessage(1));
    EXPECT_EQ(vm.nameForRow(1), "HID Receiver");  // canonical name unaffected by Driver suffix

    // Round-trip back to Bus preserves filter and restores exact Bus rows when cleared.
    vm.toggleView();
    EXPECT_EQ(vm.view(), core::DeviceView::Bus);
    EXPECT_EQ(vm.filter(), "usbhid");
    vm.setFilter("");
    EXPECT_EQ(vm.rowsRef(), busRowsBefore);
}

TEST(DeviceListVmViews, ToggleCyclesAllFourViewsAndPreservesSelection) {
    Fixture f;
    auto gpu = dev("pci-gpu", core::BusType::Pci, "AMD Radeon Graphics");
    gpu.boundDriver = "amdgpu";
    auto hub = dev("usb-hub", core::BusType::Usb, "Root Hub");
    hub.boundDriver = "hub";
    auto mouse = dev("usb-mouse", core::BusType::Usb, "HID Mouse");
    mouse.boundDriver = "usbhid";
    mouse.parent = hub.id;
    f.pal.seedDevice(gpu);
    f.pal.seedDevice(hub);
    f.pal.seedDevice(mouse);

    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();
    ASSERT_TRUE(vm.selectDeviceById(mouse.id));
    EXPECT_EQ(vm.view(), core::DeviceView::Bus);

    vm.toggleView();
    EXPECT_EQ(vm.view(), core::DeviceView::Type);
    ASSERT_TRUE(vm.selectedDeviceId().has_value());
    EXPECT_EQ(vm.selectedDeviceId()->value, "usb-mouse");

    vm.toggleView();
    EXPECT_EQ(vm.view(), core::DeviceView::Connection);
    ASSERT_TRUE(vm.selectedDeviceId().has_value());
    EXPECT_EQ(vm.selectedDeviceId()->value, "usb-mouse");
    EXPECT_GT(vm.depthForRow(vm.selectedRef()), 0);

    vm.toggleView();
    EXPECT_EQ(vm.view(), core::DeviceView::Driver);
    ASSERT_TRUE(vm.selectedDeviceId().has_value());
    EXPECT_EQ(vm.selectedDeviceId()->value, "usb-mouse");

    vm.toggleView();
    EXPECT_EQ(vm.view(), core::DeviceView::Bus);
    ASSERT_TRUE(vm.selectedDeviceId().has_value());
    EXPECT_EQ(vm.selectedDeviceId()->value, "usb-mouse");
}

TEST(DeviceListVmViews, SelectionPreservesIdAcrossRegroupAndFallsBackWhenParentDisappears) {
    Fixture f;
    auto parent = dev("usb-p", core::BusType::Usb, "AA Generic Hub");
    parent.boundDriver = "usb";
    parent.nativeId = "/sys/devices/usb1/1-1";
    auto child = dev("usb-c", core::BusType::Usb, "HID Mouse");
    child.boundDriver = "usbhid";
    child.parent = core::DeviceId{"usb-p"};
    child.nativeId = "/sys/devices/usb1/1-1/1-1:1.0";
    auto pci = dev("pci-1", core::BusType::Pci, "NVMe Drive");
    pci.boundDriver = "nvme";
    pci.nativeId = "/sys/devices/pci0000:00/0000:01:00.0";

    f.pal.seedDevice(parent);
    f.pal.seedDevice(child);
    f.pal.seedDevice(pci);
    app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
    f.facade.refresh().wait();

    auto findRow = [&](const char* id) {
        for (int i = 0; std::cmp_less(i, vm.rowsRef().size()); ++i) {
            vm.selectedRef() = i;
            if (auto sel = vm.selectedDeviceId(); sel && sel->value == id) return i;
        }
        return -1;
    };

    // 1. Select child in Bus, switch to Driver -> selection follows child's DeviceId.
    const int childRow = findRow("usb-c");
    ASSERT_GE(childRow, 0);
    vm.selectedRef() = childRow;
    vm.setView(core::DeviceView::Driver);
    ASSERT_TRUE(vm.selectedDeviceId().has_value());
    EXPECT_EQ(vm.selectedDeviceId()->value, "usb-c");

    // 2. Switch back to Bus, select the generic USB parent, then switch to Driver -> parent is
    // omitted so selection must fall back to a real selectable device row, NEVER a header.
    vm.setView(core::DeviceView::Bus);
    const int parentRow = findRow("usb-p");
    ASSERT_GE(parentRow, 0);
    vm.selectedRef() = parentRow;
    vm.setView(core::DeviceView::Driver);
    ASSERT_TRUE(vm.selectedDeviceId().has_value());
    EXPECT_FALSE(vm.isHeader(vm.selectedRef()));
    EXPECT_NE(vm.selectedDeviceId()->value, "usb-p");
}

TEST(DeviceListVmViews, EmptyAndNoMatchFeedbackInHealthyAndDegradedPostures) {
    // Healthy empty inventory with filter -> "(no devices)" takes precedence over no-match.
    {
        ChannelFixture f;
        app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
        f.facade.refresh().wait();
        vm.setFilter("anything");
        ASSERT_EQ(vm.rowsRef().size(), 1U);
        EXPECT_EQ(vm.rowsRef()[0], "(no devices)");
        EXPECT_TRUE(vm.isHeader(0));
        EXPECT_TRUE(vm.isMessage(0));
        EXPECT_FALSE(vm.selectedDeviceId().has_value());
        EXPECT_FALSE(vm.statusForRow(0).has_value());
        EXPECT_FALSE(vm.nameForRow(0).has_value());
        EXPECT_FALSE(vm.criticalityForRow(0).has_value());
    }

    // Degraded empty inventory with filter -> availability note suppresses "(no devices)".
    {
        ChannelFixture f;
        f.failOverlay();
        app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
        f.facade.refresh().wait();
        vm.setFilter("anything");
        EXPECT_TRUE(vm.rowsRef().empty());
        EXPECT_EQ(vm.availabilityNotes().size(), 1U);
    }

    // Readable nonempty inventory with no-match filter, BOTH healthy and degraded ->
    // `No devices match "<text>"` marked as message row, with no device metadata or selection,
    // and degraded availability note preserved alongside it.
    {
        ChannelFixture f;
        f.pal.seedDevice(dev("u1", core::BusType::Usb, "Logitech Mouse"));
        f.failOverlay();
        app::DeviceListVM vm(f.facade, f.bus, f.dispatcher);
        f.facade.refresh().wait();
        vm.setFilter("zzz-missing");

        ASSERT_EQ(vm.rowsRef().size(), 1U);
        EXPECT_EQ(vm.rowsRef()[0], "No devices match \"zzz-missing\"");
        EXPECT_TRUE(vm.isHeader(0));
        EXPECT_TRUE(vm.isMessage(0));
        EXPECT_FALSE(vm.selectedDeviceId().has_value());
        EXPECT_FALSE(vm.statusForRow(0).has_value());
        EXPECT_FALSE(vm.nameForRow(0).has_value());
        EXPECT_FALSE(vm.criticalityForRow(0).has_value());
        EXPECT_EQ(vm.availabilityNotes().size(), 1U);
        EXPECT_FALSE(vm.banner().empty());
    }
}
