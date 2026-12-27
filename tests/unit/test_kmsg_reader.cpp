#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "devmgr/platform/linux/kmsg_reader.hpp"

namespace fs = std::filesystem;
using devmgr::core::Error;
using devmgr::core::KernelLogQuery;
using devmgr::platform_linux::buildDeviceLogKeySet;
using devmgr::platform_linux::KmsgReader;

namespace {

class KmsgReaderFixtureTest : public ::testing::Test {
   protected:
    fs::path root_;

    void SetUp() override {
        root_ = fs::temp_directory_path() /
                ("devmgr-kmsg-" + std::to_string(::getpid()) + "-" +
                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::create_directories(root_ / "bus/pci");
        fs::create_directories(root_ / "bus/usb");
        fs::create_directories(root_ / "class/net");
        fs::create_directories(root_ / "class/block");
        fs::create_directories(root_ / "class/scsi_disk");
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    void linkSubsys(const fs::path& dir, const std::string& targetRel) {
        fs::create_directories(dir);
        fs::create_directory_symlink(root_ / targetRel, dir / "subsystem");
    }
};

}  // namespace

TEST_F(KmsgReaderFixtureTest, XhciWalkCollectsSelfAndNetAndStopsAtChildUsbDevice) {
    const fs::path xhci = root_ / "devices/pci0000:00/0000:00:14.0";
    linkSubsys(xhci, "bus/pci");

    // Child NIC under same PCI device (not an enumerated subsystem): included.
    const fs::path netEth = xhci / "net/eth0";
    linkSubsys(netEth, "class/net");
    std::ofstream(netEth / "ifindex") << "7\n";

    // Child USB device IS an enumerated subsystem (not a usb_interface under
    // usb_device): walk must NOT descend into it or include its key.
    const fs::path usbChild = xhci / "usb1/1-2";
    linkSubsys(xhci / "usb1", "bus/usb");
    linkSubsys(usbChild, "bus/usb");
    std::ofstream(usbChild / "uevent") << "DEVTYPE=usb_device\n";

    const auto ks = buildDeviceLogKeySet(xhci);
    EXPECT_FALSE(ks.truncated);
    EXPECT_TRUE(ks.keys.contains("+pci:0000:00:14.0"));
    EXPECT_TRUE(ks.keys.contains("+net:eth0"));
    EXPECT_TRUE(ks.keys.contains("n7"));
    EXPECT_FALSE(ks.keys.contains("+usb:usb1"));
    EXPECT_FALSE(ks.keys.contains("+usb:1-2"));
}

TEST_F(KmsgReaderFixtureTest, UsbDeviceDescendsIntoUsbInterfaceAndBlockChildren) {
    const fs::path usbDev = root_ / "devices/pci0000:00/usb1/1-4";
    linkSubsys(usbDev, "bus/usb");
    std::ofstream(usbDev / "uevent") << "DEVTYPE=usb_device\n";

    // usb_interface child MUST be traversed when root is usb_device.
    const fs::path usbIf = usbDev / "1-4:1.0";
    linkSubsys(usbIf, "bus/usb");
    std::ofstream(usbIf / "uevent") << "DEVTYPE=usb_interface\n";

    // Block child underneath the usb_interface.
    const fs::path blk = usbIf / "host0/target0:0:0/0:0:0:0/block/sda";
    linkSubsys(blk, "class/block");
    std::ofstream(blk / "dev") << "8:0\n";

    // Symlink loop inside usbIf must be ignored (never followed).
    fs::create_directory_symlink(usbDev, usbIf / "loop_back");

    // A nested child usb_device (e.g. behind a hub) must NOT be descended into.
    const fs::path nestedUsb = usbDev / "1-4.1";
    linkSubsys(nestedUsb, "bus/usb");
    std::ofstream(nestedUsb / "uevent") << "DEVTYPE=usb_device\n";

    const auto ks = buildDeviceLogKeySet(usbDev);
    EXPECT_FALSE(ks.truncated);
    EXPECT_TRUE(ks.keys.contains("+usb:1-4"));
    EXPECT_TRUE(ks.keys.contains("+usb:1-4:1.0"));
    EXPECT_TRUE(ks.keys.contains("+block:sda"));
    EXPECT_TRUE(ks.keys.contains("b8:0"));
    EXPECT_FALSE(ks.keys.contains("+usb:1-4.1"));
}

TEST_F(KmsgReaderFixtureTest, WalkHitsMaxDirsCapAndMarksTruncated) {
    const fs::path dev = root_ / "devices/pci0000:00/0000:00:1c.0";
    linkSubsys(dev, "bus/pci");
    for (int i = 0; i < 6; ++i) {
        fs::create_directories(dev / ("sub_" + std::to_string(i)));
    }
    const auto ks = buildDeviceLogKeySet(dev, /*maxDepth=*/16, /*maxDirs=*/3);
    EXPECT_TRUE(ks.truncated);
    EXPECT_TRUE(ks.keys.contains("+pci:0000:00:1c.0"));
}

TEST_F(KmsgReaderFixtureTest, ReadsAndFiltersFixtureKmsgFile) {
    const fs::path dev = root_ / "devices/pci0000:00/0000:00:14.0";
    linkSubsys(dev, "bus/pci");

    const fs::path kmsgFile = root_ / "kmsg.txt";
    {
        std::ofstream out(kmsgFile);
        out << "6,100,1000000,-;unrelated message\n"
               " SUBSYSTEM=pci\n"
               " DEVICE=+pci:0000:00:1f.0\n"
               "4,101,2000000,-;xhci warning\n"
               " SUBSYSTEM=pci\n"
               " DEVICE=+pci:0000:00:14.0\n"
               "6,102,3000000,-;untagged kernel message\n"
               "6,103,4000000,-;xhci ready\n"
               " SUBSYSTEM=pci\n"
               " DEVICE=+pci:0000:00:14.0\n";
    }

    KmsgReader reader(kmsgFile.string());
    const auto reply =
        reader.readDeviceLogs(dev.string(), KernelLogQuery{.fromStart = true, .limit = 10});
    ASSERT_TRUE(reply.has_value()) << reply.error().message;
    ASSERT_EQ(reply->records.size(), 2U);
    EXPECT_EQ(reply->records[0].seq, 101ULL);
    EXPECT_EQ(reply->records[0].text, "xhci warning");
    EXPECT_EQ(reply->records[1].seq, 103ULL);
    EXPECT_EQ(reply->records[1].text, "xhci ready");
    ASSERT_TRUE(reply->meta.nextSeq.has_value());
    EXPECT_EQ(*reply->meta.nextSeq, 103ULL);
    EXPECT_EQ(reply->meta.firstAvailableSeq, 100ULL);
    EXPECT_FALSE(reply->meta.lost);
}

TEST_F(KmsgReaderFixtureTest, ValidatesLimitAndMissingPaths) {
    const fs::path dev = root_ / "devices/pci0000:00/0000:00:14.0";
    linkSubsys(dev, "bus/pci");
    const fs::path kmsgFile = root_ / "kmsg.txt";
    std::ofstream(kmsgFile) << "";

    KmsgReader reader(kmsgFile.string());
    const auto badLimit =
        reader.readDeviceLogs(dev.string(), KernelLogQuery{.fromStart = true, .limit = 0});
    ASSERT_FALSE(badLimit.has_value());
    EXPECT_EQ(badLimit.error().code, Error::Code::InvalidArgs);

    const auto missingDev =
        reader.readDeviceLogs((root_ / "devices/does-not-exist").string(), KernelLogQuery{});
    ASSERT_FALSE(missingDev.has_value());
    EXPECT_EQ(missingDev.error().code, Error::Code::NotFound);

    KmsgReader missingKmsg((root_ / "no-kmsg").string());
    const auto missingNode = missingKmsg.readDeviceLogs(dev.string(), KernelLogQuery{});
    ASSERT_FALSE(missingNode.has_value());
    EXPECT_EQ(missingNode.error().code, Error::Code::Unsupported);
}
