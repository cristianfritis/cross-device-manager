#include <unistd.h>

#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "devmgr/core/hardware_history.hpp"

namespace fs = std::filesystem;
using namespace devmgr::core;

TEST(HardwareHistoryTest, CapturesSavesListsAndDiffsCrossBootChanges) {
    const fs::path dir =
        fs::temp_directory_path() / ("devmgr-hwhist-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(dir, ec);

    Device gpu;
    gpu.id = DeviceId{"pci-gpu"};
    gpu.nativeId = "/sys/devices/pci0000:00/0000:03:00.0";
    gpu.bus = BusType::Pci;
    gpu.name = "AMD GPU";
    gpu.boundDriver = "amdgpu";

    Device usb;
    usb.id = DeviceId{"usb-stick"};
    usb.nativeId = "/sys/devices/pci0000:00/usb1/1-2";
    usb.bus = BusType::Usb;
    usb.name = "USB Flash";
    usb.boundDriver = "usb-storage";

    const auto obs1 = buildHardwareObservation("hw-20261227-100000", "2026-12-27T10:00:00Z",
                                               "boot-1", "Linux", "6.12.0", {gpu, usb}, 80);
    ASSERT_TRUE(saveHardwareObservation(dir, obs1).has_value());

    // Reboot: newer kernel, GPU lost driver, USB removed, new NVMe added.
    Device gpu2 = gpu;
    gpu2.boundDriver.reset();
    Device nvme;
    nvme.id = DeviceId{"pci-nvme"};
    nvme.nativeId = "/sys/devices/pci0000:00/0000:01:00.0";
    nvme.bus = BusType::Pci;
    nvme.name = "NVMe SSD";
    nvme.boundDriver = "nvme";

    const auto obs2 = buildHardwareObservation("hw-20261227-120000", "2026-12-27T12:00:00Z",
                                               "boot-2", "Linux", "6.13.0", {gpu2, nvme}, 82);
    ASSERT_TRUE(saveHardwareObservation(dir, obs2).has_value());

    const auto listed = listHardwareObservations(dir);
    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 2U);
    EXPECT_EQ((*listed)[0].id, "hw-20261227-100000");
    EXPECT_EQ((*listed)[1].id, "hw-20261227-120000");

    const auto diff = diffHardwareObservations((*listed)[0], (*listed)[1]);
    EXPECT_FALSE(diff.empty());
    ASSERT_TRUE(diff.kernelChange.has_value());
    EXPECT_EQ(diff.kernelChange->first, "6.12.0");
    EXPECT_EQ(diff.kernelChange->second, "6.13.0");
    ASSERT_EQ(diff.added.size(), 1U);
    EXPECT_EQ(diff.added[0].id, "pci-nvme");
    ASSERT_EQ(diff.removed.size(), 1U);
    EXPECT_EQ(diff.removed[0].id, "usb-stick");
    ASSERT_EQ(diff.changed.size(), 1U);
    EXPECT_EQ(diff.changed[0].id, "pci-gpu");
    EXPECT_NE(formatHardwareDiffText(diff).find("driver: amdgpu -> (none)"), std::string::npos);

    const auto j = nlohmann::json::parse(hardwareDiffToJson(diff));
    EXPECT_EQ(j["kernel_change"]["to"], "6.13.0");
    EXPECT_EQ(j["added"].size(), 1U);

    fs::remove_all(dir, ec);
}
