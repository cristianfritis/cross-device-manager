#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_detail_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/core/device_json.hpp"
#include "devmgr/core/diagnostics.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_pal.hpp"
#include "fakes/fake_privileged_channel.hpp"

using namespace devmgr;
using namespace devmgr::core;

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

TEST(HardwareDiagnostics, ParsesPcieSpeedAndPowerState) {
    EXPECT_EQ(parsePcieSpeedTenthsGt("2.5 GT/s PCIe"), 25);
    EXPECT_EQ(parsePcieSpeedTenthsGt("5.0 GT/s PCIe"), 50);
    EXPECT_EQ(parsePcieSpeedTenthsGt("8.0 GT/s PCIe"), 80);
    EXPECT_EQ(parsePcieSpeedTenthsGt("16.0 GT/s PCIe\n"), 160);
    EXPECT_EQ(parsePcieSpeedTenthsGt("32.0 GT/s PCIe"), 320);
    EXPECT_FALSE(parsePcieSpeedTenthsGt("Unknown").has_value());
    EXPECT_FALSE(parsePcieSpeedTenthsGt("").has_value());

    EXPECT_EQ(formatPcieSpeed(80), "8.0 GT/s");
    EXPECT_EQ(formatPcieSpeed(25), "2.5 GT/s");

    EXPECT_EQ(parsePciePowerState("D0"), PciePowerState::D0);
    EXPECT_EQ(parsePciePowerState("D3hot\n"), PciePowerState::D3Hot);
    EXPECT_EQ(parsePciePowerState("D3cold"), PciePowerState::D3Cold);
    EXPECT_EQ(parsePciePowerState("other"), PciePowerState::Unknown);
}

TEST(HardwareDiagnostics, PcieVerdictDistinguishesDegradedSlotLimitedNormalAndNotJudged) {
    // CUJ 3a: x16 GPU in x16 slot negotiated x8 while D0 -> Degraded warning.
    PcieLink degraded{.currentWidth = 8,
                      .maxWidth = 16,
                      .currentSpeedTenthsGt = 160,
                      .maxSpeedTenthsGt = 160,
                      .upstreamMaxWidth = 16,
                      .upstreamMaxSpeedTenthsGt = 160,
                      .powerState = PciePowerState::D0};
    const auto dj = judgePcieLink(degraded);
    EXPECT_EQ(dj.verdict, PcieLinkVerdict::Degraded);
    EXPECT_EQ(dj.effectiveMaxWidth, 16);
    EXPECT_NE(dj.statusLabel.find("Degraded"), std::string::npos);

    // CUJ 3b: x16 card in x4 slot running at x4 -> LimitedBySlot (neutral, NOT Degraded).
    PcieLink slotLimited{.currentWidth = 4,
                         .maxWidth = 16,
                         .currentSpeedTenthsGt = 80,
                         .maxSpeedTenthsGt = 160,
                         .upstreamMaxWidth = 4,
                         .upstreamMaxSpeedTenthsGt = 80,
                         .powerState = PciePowerState::D0};
    const auto sj = judgePcieLink(slotLimited);
    EXPECT_EQ(sj.verdict, PcieLinkVerdict::LimitedBySlot);
    EXPECT_EQ(sj.effectiveMaxWidth, 4);
    EXPECT_NE(sj.statusLabel.find("Limited by slot"), std::string::npos);

    // Idle down-clocked speed at full width -> Normal + informational speed note (never warning).
    PcieLink idleDownclock{.currentWidth = 16,
                           .maxWidth = 16,
                           .currentSpeedTenthsGt = 25,
                           .maxSpeedTenthsGt = 160,
                           .upstreamMaxWidth = 16,
                           .upstreamMaxSpeedTenthsGt = 160,
                           .powerState = PciePowerState::D0};
    const auto nj = judgePcieLink(idleDownclock);
    EXPECT_EQ(nj.verdict, PcieLinkVerdict::Normal);
    EXPECT_TRUE(nj.speedBelowEffectiveMax);
    ASSERT_TRUE(nj.speedNote.has_value());
    EXPECT_NE(nj.speedNote->find("2.5 GT/s"), std::string::npos);

    // D3cold / invalid width 63 / missing upstream -> NotJudged.
    PcieLink sleeping = degraded;
    sleeping.powerState = PciePowerState::D3Cold;
    EXPECT_EQ(judgePcieLink(sleeping).verdict, PcieLinkVerdict::NotJudged);

    PcieLink width63 = degraded;
    width63.currentWidth = 63;
    EXPECT_EQ(judgePcieLink(width63).verdict, PcieLinkVerdict::NotJudged);

    PcieLink noUpstream = degraded;
    noUpstream.upstreamMaxWidth.reset();
    EXPECT_EQ(judgePcieLink(noUpstream).verdict, PcieLinkVerdict::NotJudged);
}

TEST(HardwareDiagnostics, IommuGroupSummaryListsPeersAndUnlistedCount) {
    Device gpu;
    gpu.id = DeviceId{"gpu"};
    gpu.name = "AMD Radeon GPU";
    gpu.iommuGroup = IommuGroupRef{.groupId = 14, .memberCount = 4};

    Device audio;
    audio.id = DeviceId{"audio"};
    audio.name = "HDMI Audio Controller";
    audio.iommuGroup = IommuGroupRef{.groupId = 14, .memberCount = 4};

    Device other;
    other.id = DeviceId{"nic"};
    other.name = "Wi-Fi";
    other.iommuGroup = IommuGroupRef{.groupId = 15, .memberCount = 1};

    const std::vector<Device> all{gpu, audio, other};
    const auto summary = summarizeIommuGroup(gpu, all);
    ASSERT_TRUE(summary.has_value());
    EXPECT_EQ(summary->groupId, 14);
    EXPECT_EQ(summary->totalMemberCount, 4);
    EXPECT_EQ(summary->peerNames, (std::vector<std::string>{"HDMI Audio Controller"}));
    EXPECT_EQ(summary->unlistedCount, 2);
}

TEST(HardwareDiagnostics, DriverBadgeHonorsDisabledUnknownAndExpectedUnboundRules) {
    Device nic;
    nic.id = DeviceId{"nic-1"};
    nic.bus = BusType::Pci;
    nic.name = "Realtek Ethernet";
    nic.hardwareId = "pci:v000010ECd00008168bc02sc00i00";
    nic.status = DeviceStatus::Active;
    nic.aliasModules = std::vector<std::string>{"r8169"};

    // Known not-disabled + module available -> Warning badge.
    EXPECT_EQ(judgeDriverBadge(nic, DisabledLookupState::NotDisabled),
              DriverDiagnosticBadge::NotBoundModuleAvailable);

    // Unknown disabled state (e.g. daemon down, CLI, Windows) -> NEVER warns!
    EXPECT_EQ(judgeDriverBadge(nic, DisabledLookupState::Unknown), DriverDiagnosticBadge::None);

    // Intentionally disabled -> NEVER warns!
    EXPECT_EQ(judgeDriverBadge(nic, DisabledLookupState::Disabled), DriverDiagnosticBadge::None);

    // Looked up, zero matching modules -> NoDriverInKernel info.
    nic.aliasModules = std::vector<std::string>{};
    EXPECT_EQ(judgeDriverBadge(nic, DisabledLookupState::NotDisabled),
              DriverDiagnosticBadge::NoDriverInKernel);

    // Host bridge (bc06) expected without driver -> None even with aliasModules.
    Device bridge;
    bridge.id = DeviceId{"br-1"};
    bridge.bus = BusType::Pci;
    bridge.name = "PCI Host Bridge";
    bridge.hardwareId = "pci:v00001022d000014E8bc06sc00i00";
    bridge.aliasModules = std::vector<std::string>{"amd_nb"};
    EXPECT_EQ(judgeDriverBadge(bridge, DisabledLookupState::NotDisabled),
              DriverDiagnosticBadge::None);
}

TEST(HardwareDiagnostics, WindowsProblemCodeCatalogMapsKnownAndFallbackCodes) {
    EXPECT_FALSE(describeWindowsProblemCode(0).has_value());

    const auto c28 = describeWindowsProblemCode(28);
    ASSERT_TRUE(c28.has_value());
    EXPECT_EQ(c28->code, 28U);
    EXPECT_NE(c28->summary.find("Code 28:"), std::string::npos);
    EXPECT_NE(c28->summary.find("not installed"), std::string::npos);
    EXPECT_FALSE(c28->guidance.empty());

    const auto c43 = describeWindowsProblemCode(43);
    ASSERT_TRUE(c43.has_value());
    EXPECT_NE(c43->summary.find("Code 43:"), std::string::npos);

    const auto c52 = describeWindowsProblemCode(52);
    ASSERT_TRUE(c52.has_value());
    EXPECT_NE(c52->summary.find("signature"), std::string::npos);

    const auto fallback = describeWindowsProblemCode(999);
    ASSERT_TRUE(fallback.has_value());
    EXPECT_EQ(fallback->code, 999U);
    EXPECT_NE(fallback->summary.find("Code 999:"), std::string::npos);
}

TEST(HardwareDiagnostics, DeviceDetailVmAndJsonExposeDiagnosticsAndRespectDaemonUnknown) {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler(2);
    test::FakePal pal;
    test::FakePrivilegedChannel channel;

    Device gpu;
    gpu.id = DeviceId{"pci-gpu"};
    gpu.bus = BusType::Pci;
    gpu.name = "Radeon GPU";
    gpu.nativeId = "/sys/devices/pci0000:00/0000:03:00.0";
    gpu.hardwareId = "pci:v00001002d000073FFbc03sc00i00";
    gpu.status = DeviceStatus::Active;
    gpu.pcieLink = PcieLink{.currentWidth = 8,
                            .maxWidth = 16,
                            .currentSpeedTenthsGt = 80,
                            .maxSpeedTenthsGt = 160,
                            .upstreamMaxWidth = 16,
                            .upstreamMaxSpeedTenthsGt = 160,
                            .powerState = PciePowerState::D0};
    gpu.iommuGroup = IommuGroupRef{.groupId = 9, .memberCount = 2};
    gpu.aliasModules = std::vector<std::string>{"amdgpu"};

    Device audio;
    audio.id = DeviceId{"pci-aud"};
    audio.bus = BusType::Pci;
    audio.name = "HDMI Audio";
    audio.iommuGroup = IommuGroupRef{.groupId = 9, .memberCount = 2};

    pal.seedDevice(gpu);
    pal.seedDevice(audio);

    app::DeviceService svc(bus);
    app::ApplicationFacade facade(pal, scheduler, bus, svc, &channel);
    facade.refresh().wait();

    app::DeviceDetailVM vm(facade);
    const auto doc = vm.detailDocument(gpu.id);
    ASSERT_NE(findRow(doc, "PCIe link"), nullptr);
    ASSERT_NE(findRow(doc, "PCIe status"), nullptr);
    EXPECT_EQ(findRow(doc, "PCIe status")->kind, app::DetailRowKind::Warning);
    ASSERT_NE(findRow(doc, "IOMMU group"), nullptr);
    EXPECT_NE(findRow(doc, "IOMMU group")->value.find("Group 9"), std::string::npos);
    ASSERT_NE(findRow(doc, "IOMMU peers"), nullptr);
    EXPECT_EQ(findRow(doc, "IOMMU peers")->value, "HDMI Audio");
    ASSERT_NE(findRow(doc, "Driver check"), nullptr);
    EXPECT_EQ(findRow(doc, "Driver check")->kind, app::DetailRowKind::Warning);
    EXPECT_NE(findRow(doc, "Driver check")->value.find("amdgpu"), std::string::npos);

    // JSON includes diagnostics when present and omits it when absent.
    const auto parsed = nlohmann::json::parse(deviceToJson(gpu));
    ASSERT_TRUE(parsed.contains("diagnostics"));
    EXPECT_EQ(parsed["diagnostics"]["iommuGroup"]["groupId"], 9);
    EXPECT_EQ(parsed["diagnostics"]["pcieLink"]["currentWidth"], 8);

    Device plain;
    plain.id = DeviceId{"plain-1"};
    plain.bus = BusType::Usb;
    plain.name = "Plain Mouse";
    const auto plainJson = nlohmann::json::parse(deviceToJson(plain));
    EXPECT_FALSE(plainJson.contains("diagnostics"));

    // When daemon goes down, unbound-driver warning is suppressed (Unknown state).
    channel.disabledEntries = makeError(Error::Code::Io, "helper devmgrd is not available");
    facade.refresh().wait();
    const auto degradedDoc = vm.detailDocument(gpu.id);
    EXPECT_EQ(findRow(degradedDoc, "Driver check"), nullptr);
}
