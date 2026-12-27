#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/detail_document.hpp"
#include "devmgr/app/device_detail_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/app/modules_vm.hpp"
#include "devmgr/app/snapshots_vm.hpp"
#include "devmgr/app/updates_vm.hpp"
#include "devmgr/core/terminal_width.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_pal.hpp"
#include "fakes/fake_privileged_channel.hpp"
#include "fakes/fake_update_provider.hpp"
#include "fakes/inline_ui_dispatcher.hpp"

using namespace devmgr;

namespace {

const app::DetailRow* findRow(const app::DetailDocument& doc, const std::string& label) {
    for (const auto& sec : doc.sections) {
        for (const auto& row : sec.rows) {
            if (row.label == label) return &row;
        }
    }
    return nullptr;
}

}  // namespace

TEST(DetailDocumentTest, DeviceDetailPreservesVidPidAndSignedDriverWithoutColonSplit) {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler(2);
    test::FakePal pal;

    core::Device parent;
    parent.id = core::DeviceId{"usb-parent"};
    parent.bus = core::BusType::Usb;
    parent.name = "Fixture Root Hub";
    parent.nativeId = "/sys/devices/pci0000:00/usb1/1-1";
    parent.boundDriver = "usb";
    parent.status = core::DeviceStatus::Active;

    core::Device child;
    child.id = core::DeviceId{"usb-child"};
    child.bus = core::BusType::Usb;
    child.name = "Fixture HID Interface";
    child.nativeId = "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0";
    child.vendorId = "1022";
    child.productId = "151b";
    child.hardwareId = "usb:v1022p151Bd0001";
    child.boundDriver = "usbhid";
    child.parent = parent.id;
    child.status = core::DeviceStatus::Active;

    core::Driver bound;
    bound.name = "usbhid";
    bound.version = "1.0";
    bound.isSigned = true;
    bound.signer = "Build key";
    bound.dependencies = {"hid", "usbcore"};

    pal.seedDevice(parent);
    pal.seedDevice(child);
    pal.seedDriver(child.nativeId, bound);

    app::DeviceService svc(bus);
    app::ApplicationFacade facade(pal, scheduler, bus, svc, nullptr, nullptr, &pal, nullptr);
    facade.refresh().wait();

    app::DeviceDetailVM vm(facade);
    const auto doc = vm.detailDocument(child.id);
    EXPECT_FALSE(doc.emptyMessage.has_value());
    ASSERT_GE(doc.sections.size(), 4U);

    // Canonical Name stays un-suffixed while Parent device recovers parent context.
    const auto* nameRow = findRow(doc, "Name");
    ASSERT_NE(nameRow, nullptr);
    EXPECT_EQ(nameRow->value, "Fixture HID Interface");
    EXPECT_EQ(nameRow->copyValue, "Fixture HID Interface");

    const auto* parentDevRow = findRow(doc, "Parent device");
    ASSERT_NE(parentDevRow, nullptr);
    EXPECT_EQ(parentDevRow->value, "Fixture Root Hub");

    // VID:PID is intact as label="VID:PID", value="1022:151b", monospace=true.
    const auto* vidPid = findRow(doc, "VID:PID");
    ASSERT_NE(vidPid, nullptr);
    EXPECT_EQ(vidPid->value, "1022:151b");
    EXPECT_TRUE(vidPid->monospace);
    EXPECT_EQ(vidPid->copyValue, "1022:151b");

    // Driver section preserves signed driver metadata without splitting on ':'.
    const auto* driverRow = findRow(doc, "Bound driver");
    ASSERT_NE(driverRow, nullptr);
    EXPECT_EQ(driverRow->value, "usbhid v1.0 — signed: Build key");
    EXPECT_EQ(driverRow->copyValue, "usbhid");
    EXPECT_TRUE(driverRow->monospace);

    // Legacy lines() projection stays deterministic and preserves legacy driver lines.
    const auto lines = vm.lines(child.id);
    bool sawVidPidLine = false;
    bool sawDriverLine = false;
    for (const auto& l : lines) {
        if (l == "VID:PID:     1022:151b") sawVidPidLine = true;
        if (l == "* usbhid v1.0 — signed: Build key") sawDriverLine = true;
    }
    EXPECT_TRUE(sawVidPidLine);
    EXPECT_TRUE(sawDriverLine);
}

TEST(DetailDocumentTest, DeviceDetailEmptyStateAndSparseOmission) {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler(2);
    test::FakePal pal;
    core::Device sparse;
    sparse.id = core::DeviceId{"s1"};
    sparse.bus = core::BusType::Usb;
    sparse.name = "Sparse";
    sparse.status = core::DeviceStatus::Active;
    pal.seedDevice(sparse);

    app::DeviceService svc(bus);
    app::ApplicationFacade facade(pal, scheduler, bus, svc);
    facade.refresh().wait();

    app::DeviceDetailVM vm(facade);
    const auto emptyDoc = vm.detailDocument(std::nullopt);
    EXPECT_TRUE(emptyDoc.empty());
    EXPECT_EQ(emptyDoc.emptyMessage, "(no device selected)");
    EXPECT_EQ(vm.lines(std::nullopt), std::vector<std::string>{"(no device selected)"});

    // Sparse device omits Connection and properties and Driver sections, and
    // keeps Id in the collapsed-by-default Advanced & identifiers section.
    const auto doc = vm.detailDocument(sparse.id);
    ASSERT_EQ(doc.sections.size(), 3U);
    EXPECT_EQ(doc.sections[0].title, "Identity");
    EXPECT_EQ(doc.sections[1].title, "Current state");
    EXPECT_EQ(doc.sections[2].title, "Advanced & identifiers");
    EXPECT_TRUE(doc.sections[2].collapsedByDefault);
    EXPECT_EQ(findRow(doc, "VID:PID"), nullptr);
    EXPECT_EQ(findRow(doc, "Serial"), nullptr);
    ASSERT_NE(findRow(doc, "Id"), nullptr);
    EXPECT_EQ(findRow(doc, "Id")->value, "s1");
}

TEST(DetailDocumentTest, ModulesUpdatesSnapshotsStructuredDetailsAndStableIds) {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler(2);
    test::FakePal pal;
    test::FakePrivilegedChannel channel;
    tests::FakeUpdateProvider fwupd;
    fwupd.id_ = "fwupd";
    test::InlineUiDispatcher dispatcher;

    // Seed a module with CJK characters to verify cell-width column padding.
    pal.seedLoadedModule(
        core::LoadedModule{.name = "日本語モジュール", .sizeBytes = 4096, .refCount = 1});
    core::Driver modInfo;
    modInfo.name = "日本語モジュール";
    modInfo.version = "2.1";
    modInfo.path = "/lib/modules/test.ko";
    modInfo.isSigned = true;
    modInfo.signer = "Test Key";
    pal.seedDriver("/any", modInfo);

    core::UpdateCandidate cand;
    cand.providerId = "fwupd";
    cand.id = "cand-42";
    cand.displayName = "日本語ファームウェア更新テスト名前長すぎるデバイス";
    cand.currentVersion = "1.0";
    cand.candidateVersion = "2.0";
    cand.facts = {.updatable = true, .supported = true, .needsRebootAfterUpdate = true};
    cand.details.emplace_back("vendor", "ACME:Corp");
    cand.releases.push_back(core::ReleaseInfo{.version = "2.0",
                                              .summary = "Fix: reboot",
                                              .remoteId = "lvfs",
                                              .checksum = "abc",
                                              .localCab = true});
    fwupd.enumerateResult_ = std::vector<core::UpdateCandidate>{cand};

    core::SnapshotMeta meta;
    meta.id = std::string(64, 'a');
    meta.createdAtUtc = 1600000000;
    meta.trigger = core::SnapshotTrigger::Manual;
    meta.reason = {.verb = "", .subject = "日本語スナップショット理由テスト長い"};
    meta.entryCount = 3;
    meta.modprobeFileCount = 1;
    channel.snapshotMetas = {meta};

    app::DeviceService svc(bus);
    app::ApplicationFacade facade(pal, scheduler, bus, svc, &channel, nullptr, &pal, &pal,
                                  {&fwupd});
    facade.refreshUpdates().get();
    facade.refreshSnapshots().get();

    // ModulesVM
    app::ModulesVM modulesVm(facade, bus, scheduler, dispatcher);
    modulesVm.rebuild();
    modulesVm.fillSignatures().wait();
    ASSERT_EQ(modulesVm.rowsRef().size(), 1U);
    EXPECT_EQ(modulesVm.rowsRef()[0].find("yes (Test Key)"),
              std::string("日本語モジュール").size() +
                  (28U - core::displayWidth("日本語モジュール")) + 1U);
    const auto modDoc = modulesVm.detailDocument();
    EXPECT_FALSE(modDoc.empty());
    ASSERT_NE(findRow(modDoc, "Module"), nullptr);
    EXPECT_EQ(findRow(modDoc, "Module")->value, "日本語モジュール");
    EXPECT_EQ(findRow(modDoc, "Signed")->value, "yes (Test Key)");

    // UpdatesVM
    app::UpdatesVM updatesVm(facade, bus, dispatcher);
    updatesVm.rebuild();
    EXPECT_EQ(updatesVm.selectedCandidateId(), "fwupd:cand-42");
    // Row 0 is the "Available updates (1)" section header; row 1 is the item.
    ASSERT_EQ(updatesVm.rowsRef().size(), 2U);
    EXPECT_TRUE(updatesVm.isHeader(0));
    EXPECT_EQ(updatesVm.rowsRef()[0], "── Available updates (1) ──");
    // "->" starts at indent(2) + provider(6) + sp(1) + name(20) + sp(1) + "1.0 "(4) = 34
    // even with CJK displayName.
    const std::size_t arrowPos = updatesVm.rowsRef()[1].find("->");
    ASSERT_NE(arrowPos, std::string::npos);
    EXPECT_EQ(core::displayWidth(std::string_view(updatesVm.rowsRef()[1]).substr(0, arrowPos)),
              34U);
    const auto updDoc = updatesVm.detailDocument();
    EXPECT_EQ(updDoc.headerTitle, cand.displayName);
    ASSERT_NE(findRow(updDoc, "vendor"), nullptr);
    EXPECT_EQ(findRow(updDoc, "vendor")->value, "ACME:Corp");
    ASSERT_NE(findRow(updDoc, "Candidate"), nullptr);
    EXPECT_EQ(findRow(updDoc, "Candidate")->copyValue, "2.0");
    ASSERT_NE(findRow(updDoc, "Verification"), nullptr);

    // SnapshotsVM
    app::SnapshotsVM snapshotsVm(facade, bus, dispatcher);
    snapshotsVm.rebuild();
    ASSERT_EQ(snapshotsVm.rowsRef().size(), 1U);
    EXPECT_LE(core::displayWidth(snapshotsVm.rowsRef()[0]), 69U);
    const auto snapDoc = snapshotsVm.detailDocument();
    ASSERT_NE(findRow(snapDoc, "Id"), nullptr);
    EXPECT_EQ(findRow(snapDoc, "Id")->copyValue, std::string(64, 'a'));
    ASSERT_NE(findRow(snapDoc, "Parent"), nullptr);
    EXPECT_FALSE(findRow(snapDoc, "Parent")->copyValue.has_value());
}
