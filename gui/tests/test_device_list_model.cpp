#include <gtest/gtest.h>

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QSignalSpy>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/pal/hotplug_event.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_pal.hpp"
#include "gui/src/device_list_model.hpp"
#include "gui/src/qt_ui_dispatcher.hpp"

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

// Same shape as tests/unit/test_device_list_vm.cpp's Fixture, but with the
// real QtUiDispatcher: cross-thread posts (refresh on the scheduler) are
// delivered by processEvents() on this thread; same-thread publishes
// (applyDelta below) run the rebuild synchronously via auto-connection.
struct Fixture {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler{2};
    test::FakePal pal;
    app::DeviceService svc{bus};
    gui::QtUiDispatcher dispatcher;
    app::ApplicationFacade facade{pal, scheduler, bus, svc};
    app::DeviceListVM vm{facade, bus, dispatcher};

    void refreshAndPump() {
        facade.refresh().wait();            // publish happened → rebuild queued
        QCoreApplication::processEvents();  // deliver it on this (GUI) thread
    }
};
}  // namespace

TEST(DeviceListModelTest, InvariantsHoldAcrossRefreshFilterAndDelta) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    f.pal.seedDevice(dev("p1", core::BusType::Pci, "GPU"));
    gui::DeviceListModel model(f.vm);
    // Fatal => any QAbstractItemModel contract violation aborts the test run.
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);

    f.refreshAndPump();
    // Top-level rows are the 2 bus group nodes (PCI, USB), each with 1 child device.
    ASSERT_EQ(model.rowCount(), 2);
    EXPECT_EQ(model.rowCount(model.index(0, 0)), 1);
    EXPECT_EQ(model.rowCount(model.index(1, 0)), 1);

    f.vm.setFilter("mouse");  // direct rebuild on this thread, reset-bracketed
    ASSERT_EQ(model.rowCount(), 1);
    EXPECT_EQ(model.rowCount(model.index(0, 0)), 1);

    f.svc.applyDelta(pal::HotplugEvent{.action = pal::HotplugEvent::Action::Added,
                                       .device = dev("u2", core::BusType::Usb, "Keyboard")});
    f.vm.setFilter("");  // clear the filter so both USB devices are visible again
    ASSERT_EQ(model.rowCount(), 2);
    EXPECT_EQ(model.rowCount(model.index(1, 0)), 2);
}

TEST(DeviceListModelTest, ResetSignalsBracketEveryRebuild) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    gui::DeviceListModel model(f.vm);
    QSignalSpy aboutSpy(&model, &QAbstractItemModel::modelAboutToBeReset);
    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);

    f.refreshAndPump();
    EXPECT_EQ(aboutSpy.count(), 1);
    EXPECT_EQ(resetSpy.count(), 1);

    f.vm.setFilter("nomatch");
    EXPECT_EQ(aboutSpy.count(), 2);
    EXPECT_EQ(resetSpy.count(), 2);
}

TEST(DeviceListModelTest, HeaderRowsAreDisabledDeviceRowsSelectable) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    gui::DeviceListModel model(f.vm);
    f.refreshAndPump();

    ASSERT_EQ(model.rowCount(), 1);  // 1 USB group node
    const QModelIndex groupIdx = model.index(0, 0);
    // Group headers are enabled (expandable/collapsible) but NOT selectable.
    EXPECT_TRUE(model.flags(groupIdx).testFlag(Qt::ItemIsEnabled));
    EXPECT_FALSE(model.flags(groupIdx).testFlag(Qt::ItemIsSelectable));
    EXPECT_TRUE(f.vm.isHeader(model.flatVmRowForIndex(groupIdx)));

    ASSERT_EQ(model.rowCount(groupIdx), 1);
    const QModelIndex devIdx = model.index(0, 0, groupIdx);
    EXPECT_TRUE(model.flags(devIdx).testFlag(Qt::ItemIsSelectable));
    EXPECT_TRUE(model.flags(devIdx).testFlag(Qt::ItemIsEnabled));
    EXPECT_FALSE(f.vm.isHeader(model.flatVmRowForIndex(devIdx)));
}

TEST(DeviceListModelTest, DataMirrorsVmRows) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Mouse"));
    f.pal.seedDevice(dev("p1", core::BusType::Pci, "GPU"));
    gui::DeviceListModel model(f.vm);
    f.refreshAndPump();

    ASSERT_EQ(model.rowCount(), 2);
    const QModelIndex pciGroup = model.index(0, 0);
    const QModelIndex usbGroup = model.index(1, 0);
    EXPECT_EQ(model.data(pciGroup, Qt::DisplayRole).toString(), QStringLiteral("PCI (1)"));
    EXPECT_EQ(model.data(usbGroup, Qt::DisplayRole).toString(), QStringLiteral("USB (1)"));
    EXPECT_TRUE(model.data(pciGroup, Qt::DecorationRole).isValid());

    const QModelIndex gpuIdx = model.index(0, 0, pciGroup);
    const QModelIndex mouseIdx = model.index(0, 0, usbGroup);
    EXPECT_TRUE(model.data(gpuIdx, Qt::DisplayRole).toString().contains(QStringLiteral("GPU")));
    EXPECT_TRUE(model.data(mouseIdx, Qt::DisplayRole).toString().contains(QStringLiteral("Mouse")));
    EXPECT_EQ(model.indexForDeviceId(core::DeviceId{"p1"}), gpuIdx);
    EXPECT_EQ(model.indexForDeviceId(core::DeviceId{"u1"}), mouseIdx);
}

TEST(DeviceListModelTest, NoMatchMessageExposesFullAccessibleTextAndIsNonSelectable) {
    Fixture f;
    f.pal.seedDevice(dev("u1", core::BusType::Usb, "Logitech Mouse"));
    gui::DeviceListModel model(f.vm);
    f.refreshAndPump();

    const std::string longFilter =
        "very-long-nonexistent-modalias-usb:v1234p5678d0100dc00dsc00dp00ic03isc01ip02in00";
    f.vm.setFilter(longFilter);

    ASSERT_EQ(model.rowCount(), 1);
    const QModelIndex idx = model.index(0, 0);
    const std::string expected = "No devices match \"" + longFilter + "\"";
    EXPECT_EQ(model.data(idx, Qt::DisplayRole).toString().toStdString(), expected);
    EXPECT_EQ(model.data(idx, Qt::AccessibleTextRole).toString().toStdString(), expected);
    EXPECT_EQ(model.flags(idx), Qt::NoItemFlags);
    EXPECT_FALSE(model.data(idx, Qt::DecorationRole).isValid());
}
