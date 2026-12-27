#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "devmgr/core/diagnostics.hpp"
#include "devmgr/platform/linux/linux_hardware_diagnostics.hpp"

namespace fs = std::filesystem;
using namespace devmgr;
using namespace devmgr::platform_linux;

namespace {

void writeFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path);
    out << content;
}

class LinuxHardwareDiagTest : public ::testing::Test {
   protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() /
                ("devmgr-hwdiag-test-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::remove_all(root_);
        fs::create_directories(root_);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }
    fs::path root_;
};

}  // namespace

TEST_F(LinuxHardwareDiagTest, ReadsPcieLinkAndCachesUpstreamPortMaxima) {
    const fs::path port = root_ / "sys/devices/pci0000:00/0000:00:01.0";
    const fs::path gpu = port / "0000:01:00.0";
    writeFile(port / "max_link_width", "16\n");
    writeFile(port / "max_link_speed", "16.0 GT/s PCIe\n");
    writeFile(gpu / "current_link_width", "8\n");
    writeFile(gpu / "max_link_width", "16\n");
    writeFile(gpu / "current_link_speed", "8.0 GT/s PCIe\n");
    writeFile(gpu / "max_link_speed", "16.0 GT/s PCIe\n");
    writeFile(gpu / "power_state", "D0\n");

    HardwareDiagPassCache cache;
    const auto link = readSysfsPcieLink(gpu, cache);
    ASSERT_TRUE(link.has_value());
    EXPECT_EQ(link->currentWidth, 8);
    EXPECT_EQ(link->maxWidth, 16);
    EXPECT_EQ(link->currentSpeedTenthsGt, 80);
    EXPECT_EQ(link->maxSpeedTenthsGt, 160);
    EXPECT_EQ(link->upstreamMaxWidth, 16);
    EXPECT_EQ(link->upstreamMaxSpeedTenthsGt, 160);
    EXPECT_EQ(link->powerState, core::PciePowerState::D0);
    EXPECT_EQ(core::judgePcieLink(*link).verdict, core::PcieLinkVerdict::Degraded);
    EXPECT_EQ(cache.upstreamPcie.size(), 1U);
}

TEST_F(LinuxHardwareDiagTest, ReadsIommuGroupAndMemberCountFromSymlink) {
    const fs::path groupDir = root_ / "sys/kernel/iommu_groups/12";
    writeFile(groupDir / "devices/0000:01:00.0", "");
    writeFile(groupDir / "devices/0000:01:00.1", "");
    const fs::path devDir = root_ / "sys/devices/pci0000:00/0000:01:00.0";
    fs::create_directories(devDir);
    fs::create_directory_symlink(groupDir, devDir / "iommu_group");

    HardwareDiagPassCache cache;
    const auto iommu = readSysfsIommuGroup(devDir, cache);
    ASSERT_TRUE(iommu.has_value());
    EXPECT_EQ(iommu->groupId, 12);
    EXPECT_EQ(iommu->memberCount, 2);
    EXPECT_EQ(cache.iommuMemberCount.at(12), 2);
}

TEST_F(LinuxHardwareDiagTest, AbsentSysfsAttributesReturnNulloptGracefully) {
    const fs::path devDir = root_ / "sys/devices/platform/dummy";
    fs::create_directories(devDir);
    HardwareDiagPassCache cache;
    EXPECT_FALSE(readSysfsPcieLink(devDir, cache).has_value());
    EXPECT_FALSE(readSysfsIommuGroup(devDir, cache).has_value());
}
