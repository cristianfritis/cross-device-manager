#include <gtest/gtest.h>

#include <QCoreApplication>
#include <string>
#include <vector>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_detail_vm.hpp"
#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/app/modules_vm.hpp"
#include "devmgr/core/criticality.hpp"
#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/models.hpp"
#include "devmgr/pal/criticality.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_criticality_prober.hpp"
#include "fakes/fake_pal.hpp"
#include "gui/src/device_list_model.hpp"
#include "gui/src/module_list_model.hpp"
#include "gui/src/qt_ui_dispatcher.hpp"

// R6 (task 11.2): the GUI is colourless this cycle (DESIGN §9 temporary parity
// exception), so every state the TUI colours it must convey in words from the
// SAME shared VM/core field. These offscreen tests prove the two GUI-only
// consequences of R6 — that the device list/detail show the canonical
// `core::displayDeviceName` (not the raw kernel address) and that criticality
// rides as text, not colour — against the exact seam the composition root
// builds (real QtUiDispatcher + criticality prober).

using namespace devmgr;

namespace {

constexpr const char* kRootDiskPath = "/sys/devices/pci0000:00/0000:c1:00.0";

core::Device device(std::string id, core::BusType bus, std::string name, std::string nativeId) {
    core::Device d;
    d.id = core::DeviceId{std::move(id)};
    d.bus = bus;
    d.name = std::move(name);
    d.nativeId = std::move(nativeId);
    d.vendorId = "1022";
    d.productId = "151b";
    d.status = core::DeviceStatus::Active;
    return d;
}

// Same wiring the GUI composition root uses: the real QtUiDispatcher delivers a
// cross-thread refresh to this (GUI) thread via processEvents(), and the
// criticality prober is present so the essential-device path is reachable.
struct Fixture {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler{2};
    test::FakePal pal;
    test::FakeCriticalityProber prober;
    app::DeviceService svc{bus};
    gui::QtUiDispatcher dispatcher;
    app::ApplicationFacade facade{pal, scheduler, bus, svc, nullptr, &prober, &pal, &pal};
    app::DeviceListVM listVm{facade, bus, dispatcher};
    app::DeviceDetailVM detailVm{facade};

    void refreshAndPump() {
        facade.refresh().wait();            // publish happened → rebuild queued
        QCoreApplication::processEvents();  // deliver it on this (GUI) thread
    }
};

std::string indexText(const QAbstractItemModel& model, const QModelIndex& idx) {
    return model.data(idx, Qt::DisplayRole).toString().toStdString();
}

QModelIndex findIndexContaining(const QAbstractItemModel& model, const std::string& needle,
                                const QModelIndex& parent = QModelIndex()) {
    for (int i = 0; i < model.rowCount(parent); ++i) {
        const QModelIndex idx = model.index(i, 0, parent);
        if (indexText(model, idx).find(needle) != std::string::npos) return idx;
        if (const QModelIndex child = findIndexContaining(model, needle, idx); child.isValid())
            return child;
    }
    return {};
}

std::string rowText(const QAbstractItemModel& model, int row) {
    return model.data(model.index(row, 0), Qt::DisplayRole).toString().toStdString();
}

int rowContaining(const QAbstractItemModel& model, const std::string& needle) {
    for (int i = 0; i < model.rowCount(); ++i)
        if (rowText(model, i).find(needle) != std::string::npos) return i;
    return -1;
}

bool lineContains(const std::vector<std::string>& lines, const std::string& label,
                  const std::string& value) {
    for (const auto& l : lines)
        if (l.find(label) != std::string::npos && l.find(value) != std::string::npos) return true;
    return false;
}

}  // namespace

// Scenario "GUI shows the same canonical name": an uncatalogued device whose raw
// name IS the kernel address but whose udev properties resolve a vendor+class
// name. The list label and the detail Name: row must both be that canonical
// string — the very one the TUI reads — with the address demoted to its own row.
TEST(GuiR6Parity, CanonicalNameInListAndDetailMatchesTheCoreFormatter) {
    Fixture f;
    core::Device dev =
        device("p1", core::BusType::Pci, "0000:c5:00.4", "/sys/devices/pci0000:c5/0000:c5:00.4");
    dev.properties["ID_VENDOR_FROM_DATABASE"] = "Advanced Micro Devices, Inc. [AMD]";
    dev.properties["ID_PCI_SUBCLASS_FROM_DATABASE"] = "USB controller";
    const std::string canonical = core::displayDeviceName(dev);
    ASSERT_EQ(canonical, "AMD USB controller");  // guards the fixture, not the SUT
    f.pal.seedDevice(dev);

    gui::DeviceListModel model(f.listVm);
    f.refreshAndPump();

    const QModelIndex idx = findIndexContaining(model, canonical);
    ASSERT_TRUE(idx.isValid()) << "list did not show the canonical name";
    const std::string text = indexText(model, idx);
    EXPECT_LT(text.find(canonical), text.find("0000:c5:00.4"))
        << "canonical name is not the primary label: " << text;
    EXPECT_LT(text.find(canonical), text.find("1022:151b"))
        << "canonical name is not the primary label: " << text;

    f.listVm.selectedRef() = model.flatVmRowForIndex(idx);
    const auto lines = f.detailVm.lines(f.listVm.selectedDeviceId());
    EXPECT_TRUE(lineContains(lines, "Name:", canonical));
    EXPECT_TRUE(lineContains(lines, "Address:", "0000:c5:00.4"));
}

TEST(GuiR6Parity, EssentialDeviceCriticalityIsTextNotColour) {
    Fixture f;
    f.prober.next = pal::CriticalityFacts{.rootBackingPaths = {kRootDiskPath},
                                          .bootBackingPaths = {},
                                          .keyboardPaths = {},
                                          .pointerPaths = {}};
    f.pal.seedDevice(device("p1", core::BusType::Pci, "NVMe SSD", kRootDiskPath));
    f.pal.seedDevice(device("p2", core::BusType::Pci, "Audio Coprocessor",
                            "/sys/devices/pci0000:00/0000:c3:00.5"));

    gui::DeviceListModel model(f.listVm);
    f.refreshAndPump();

    const std::string word = core::displayCriticality(core::Criticality::Essential);
    ASSERT_FALSE(word.empty());

    const QModelIndex essentialIdx = findIndexContaining(model, "NVMe SSD");
    ASSERT_TRUE(essentialIdx.isValid());
    EXPECT_NE(indexText(model, essentialIdx).find(word), std::string::npos)
        << "essential device row lacks the criticality word: " << indexText(model, essentialIdx);

    EXPECT_FALSE(model.data(essentialIdx, Qt::DecorationRole).isValid());
    EXPECT_FALSE(model.data(essentialIdx, Qt::ForegroundRole).isValid());

    const QModelIndex ordinaryIdx = findIndexContaining(model, "Audio Coprocessor");
    ASSERT_TRUE(ordinaryIdx.isValid());
    EXPECT_EQ(indexText(model, ordinaryIdx).find(word), std::string::npos);

    f.listVm.selectedRef() = model.flatVmRowForIndex(essentialIdx);
    EXPECT_TRUE(lineContains(f.detailVm.lines(f.listVm.selectedDeviceId()), "Risk:", word));
}

TEST(GuiR6Parity, EssentialModuleCriticalityIsTextInTheModuleList) {
    Fixture f;
    f.pal.seedLoadedModule(core::LoadedModule{.name = "amdgpu", .sizeBytes = 1, .refCount = 0});
    f.pal.seedLoadedModule(core::LoadedModule{.name = "uvcvideo", .sizeBytes = 1, .refCount = 0});
    app::ModulesVM modulesVm{f.facade, f.bus, f.scheduler, f.dispatcher};
    gui::ModuleListModel model(modulesVm);

    const std::string word = core::displayCriticality(core::Criticality::Essential);
    const int amdgpuRow = rowContaining(model, "amdgpu");
    const int uvcRow = rowContaining(model, "uvcvideo");
    ASSERT_GE(amdgpuRow, 0);
    ASSERT_GE(uvcRow, 0);

    EXPECT_NE(rowText(model, amdgpuRow).find(word), std::string::npos)
        << "essential module row lacks the criticality word: " << rowText(model, amdgpuRow);
    EXPECT_EQ(rowText(model, uvcRow).find(word), std::string::npos);
}

TEST(GuiR6Parity, UndecoratedQtModelRowsMatchVmStringsInBusAndDriver) {
    Fixture f;
    auto parent = device("usb-p", core::BusType::Usb, "Fixture Root Hub",
                         "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-1");
    parent.boundDriver = "usb";
    auto child = device("usb-c", core::BusType::Usb, "Fixture HID Interface",
                        "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-1/1-1:1.0");
    child.boundDriver = "usbhid";
    child.parent = parent.id;
    f.pal.seedDevice(parent);
    f.pal.seedDevice(child);

    gui::DeviceListModel model(f.listVm);
    f.refreshAndPump();

    // Bus view: collapsible USB group with 2 child devices, no Driver parent suffix.
    ASSERT_EQ(model.rowCount(), 1);
    const QModelIndex usbGroup = model.index(0, 0);
    EXPECT_EQ(indexText(model, usbGroup), "USB (2)");
    ASSERT_EQ(model.rowCount(usbGroup), 2);
    for (int i = 0; i < model.rowCount(usbGroup); ++i) {
        EXPECT_EQ(indexText(model, model.index(i, 0, usbGroup)).find(" — "), std::string::npos);
    }

    // Driver view: usbhid group with 1 suffixed child row; detail Name stays canonical.
    f.listVm.setView(core::DeviceView::Driver);
    ASSERT_EQ(model.rowCount(), 1);
    const QModelIndex drvGroup = model.index(0, 0);
    EXPECT_EQ(indexText(model, drvGroup), "usbhid (1)");
    ASSERT_EQ(model.rowCount(drvGroup), 1);
    const QModelIndex childIdx = model.index(0, 0, drvGroup);
    EXPECT_NE(indexText(model, childIdx).find("Fixture HID Interface — Fixture Root Hub"),
              std::string::npos);

    f.listVm.selectedRef() = model.flatVmRowForIndex(childIdx);
    const auto lines = f.detailVm.lines(f.listVm.selectedDeviceId());
    EXPECT_TRUE(lineContains(lines, "Name:", "Fixture HID Interface"));
    for (const auto& l : lines) {
        if (l.starts_with("Name:")) EXPECT_EQ(l.find(" — "), std::string::npos) << l;
    }
}
