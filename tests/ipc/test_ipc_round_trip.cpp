#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "devmgr/core/models.hpp"
#include "devmgr/core/snapshot_diff.hpp"
#include "devmgr/core/snapshot_models.hpp"
#include "devmgr/platform/linux/dbus_privileged_channel.hpp"

namespace fs = std::filesystem;
using devmgr::core::Error;
using devmgr::platform_linux::DbusPrivilegedChannel;

namespace {

devmgr::core::Device deviceAt(const std::string& path) {
    devmgr::core::Device d;
    d.id = devmgr::core::DeviceId{"ipc-test"};
    d.nativeId = path;
    d.name = "ipc test device";
    return d;
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p);
    std::string s;
    std::getline(in, s);
    return s;
}

// Runs the real `devmgr` recovery binary on the private session bus and returns
// its exit code plus captured stdout. Driving the shipped executable (not the
// channel directly) is the point: it proves argv parsing, exit codes, and the
// D-Bus round-trip end to end. Inherits DBUS_SESSION_BUS_ADDRESS from
// dbus-run-session, so it reaches the same daemon the fixture started.
struct CliRun {
    int code;
    std::string out;
};

CliRun runCli(const std::string& args) {
    const std::string cmd = std::string(DEVMGR_CLI_BIN) + " --bus session " + args + " 2>/dev/null";
    std::string out;
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (pipe == nullptr) return {-1, out};
    std::array<char, 512> buffer{};
    size_t n = 0;
    while ((n = ::fread(buffer.data(), 1, buffer.size(), pipe)) > 0) out.append(buffer.data(), n);
    const int status = ::pclose(pipe);
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, out};
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

// Spawns devmgrd on the private session bus (the whole binary runs under
// dbus-run-session — see CMake add_test) against a fake sysfs tree.
class IpcRoundTripTest : public ::testing::Test {
   protected:
    fs::path root_;
    fs::path device_;
    pid_t daemonPid_ = -1;

    void SetUp() override {
        root_ = fs::temp_directory_path() /
                ("devmgr-ipc-" + std::to_string(::getpid()) + "-" +
                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
        device_ = root_ / "devices/pci0000:00/usb1/1-4";
        fs::create_directories(device_);
        std::ofstream(device_ / "authorized") << "1";
        fs::create_directories(root_ / "bus/usb");
        fs::create_directory_symlink(root_ / "bus/usb", device_ / "subsystem");
        std::ofstream(device_ / "idVendor") << "0x1234";
        std::ofstream(device_ / "idProduct") << "0x5678";
        std::ofstream(device_ / "serial") << "IPCSER";
        std::ofstream(root_ / "mounts") << "";  // no storage facts by default
        // Private modprobe.d: snapshot payloads must never capture (or restore
        // over) the host's real /etc/modprobe.d.
        fs::create_directories(root_ / "modprobe.d");
    }

    void startDaemon(const char* authority, const std::string& kmsgPath = {}) {
        daemonPid_ = ::fork();
        ASSERT_NE(daemonPid_, -1);
        if (daemonPid_ == 0) {
            if (kmsgPath.empty()) {
                ::execl(DEVMGRD_BIN, "devmgrd", "--bus", "session", "--sysfs-root", root_.c_str(),
                        "--mounts-path", (root_ / "mounts").c_str(), "--state-dir",
                        (root_ / "state").c_str(), "--modprobe-dir", (root_ / "modprobe.d").c_str(),
                        "--authority", authority, static_cast<char*>(nullptr));
            } else {
                ::execl(DEVMGRD_BIN, "devmgrd", "--bus", "session", "--sysfs-root", root_.c_str(),
                        "--mounts-path", (root_ / "mounts").c_str(), "--state-dir",
                        (root_ / "state").c_str(), "--modprobe-dir", (root_ / "modprobe.d").c_str(),
                        "--kmsg-path", kmsgPath.c_str(), "--authority", authority,
                        static_cast<char*>(nullptr));
            }
            ::_exit(127);
        }
        // Up when a bogus-path call stops failing with "helper unavailable".
        DbusPrivilegedChannel probe(DbusPrivilegedChannel::Bus::Session);
        for (int i = 0; i < 100; ++i) {
            auto r = probe.setDeviceEnabled(deviceAt("/nonexistent"), false);
            if (!r.has_value() && r.error().code == Error::Code::NotFound) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        FAIL() << "devmgrd did not come up on the session bus";
    }

    void stopDaemon() {
        if (daemonPid_ > 0) {
            ::kill(daemonPid_, SIGTERM);
            int status = 0;
            ::waitpid(daemonPid_, &status, 0);
            daemonPid_ = -1;
        }
    }

    void TearDown() override {
        stopDaemon();
        std::error_code ec;
        fs::remove_all(root_, ec);
    }
};

}  // namespace

TEST_F(IpcRoundTripTest, DisableAndEnableFlipAuthorizedThroughTheBus) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto off = channel.setDeviceEnabled(deviceAt(device_.string()), false);
    ASSERT_TRUE(off.has_value()) << off.error().message;
    EXPECT_EQ(readFile(device_ / "authorized"), "0");
    auto on = channel.setDeviceEnabled(deviceAt(device_.string()), true);
    ASSERT_TRUE(on.has_value()) << on.error().message;
    EXPECT_EQ(readFile(device_ / "authorized"), "1");
}

TEST_F(IpcRoundTripTest, GuardRefusalArrivesAsConflictWithReason) {
    // Fake tree where the target USB device hosts the root filesystem's disk.
    const fs::path block = device_ / "1-4:1.0/host7/block/sdb";
    fs::create_directories(block);
    fs::create_directories(root_ / "class/block");
    fs::create_directory_symlink(block, root_ / "class/block/sdb");
    fs::create_directories(root_ / "dev");
    std::ofstream(root_ / "dev/sdb") << "";
    std::ofstream(root_ / "mounts") << (root_ / "dev/sdb").string() + " / ext4 rw 0 0\n";

    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.setDeviceEnabled(deviceAt(device_.string()), false);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::Conflict);
    EXPECT_EQ(r.error().message, "backs the root filesystem");
    EXPECT_EQ(readFile(device_ / "authorized"), "1");  // untouched
}

TEST_F(IpcRoundTripTest, DeniedAuthorityArrivesAsPermission) {
    startDaemon("deny-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.setDeviceEnabled(deviceAt(device_.string()), false);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::Permission);
}

TEST_F(IpcRoundTripTest, MissingDeviceArrivesAsNotFound) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.setDeviceEnabled(deviceAt((root_ / "devices/ghost").string()), false);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::NotFound);
}

TEST_F(IpcRoundTripTest, DeviceWithoutAuthorizedAttrArrivesAsUnsupported) {
    const fs::path pci = root_ / "devices/pci0000:00/0000:00:02.0";
    fs::create_directories(pci);
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.setDeviceEnabled(deviceAt(pci.string()), false);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::Unsupported);
}

TEST_F(IpcRoundTripTest, AbsentDaemonIsHelperUnavailableIo) {
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.setDeviceEnabled(deviceAt(device_.string()), false);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::Io);
    EXPECT_EQ(r.error().message, "helper devmgrd is not available");
}

TEST_F(IpcRoundTripTest, DisabledDeviceAppearsInBulkListAndClearsOnEnable) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
    auto list = channel.listDisabledDevices();
    ASSERT_TRUE(list.has_value()) << list.error().message;
    ASSERT_EQ(list->size(), 1U);
    EXPECT_EQ((*list)[0].mechanism, "authorized");
    EXPECT_EQ((*list)[0].key.serial, "IPCSER");
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), true).has_value());
    auto after = channel.listDisabledDevices();
    ASSERT_TRUE(after.has_value());
    EXPECT_TRUE(after->empty());
}

TEST_F(IpcRoundTripTest, DesiredStateSurvivesDaemonRestartAndSweepReapplies) {
    startDaemon("allow-all");
    {
        DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
        ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
    }
    stopDaemon();
    std::ofstream(device_ / "authorized") << "1";  // "replug": kernel re-enables
    startDaemon("allow-all");                      // sweep must re-disable
    for (int i = 0; i < 100 && readFile(device_ / "authorized") != "0"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(readFile(device_ / "authorized"), "0");
}

TEST_F(IpcRoundTripTest, SurgicalUnbindGoesThroughTheBusAndSkipsTheStore) {
    // PCI device bound to a driver in the fake tree (Task 3 layout). A tiny
    // watcher mirrors what real sysfs does on write to unbind/bind so devmgrd's
    // post-write state verification runs end-to-end over the bus.
    const fs::path pci = root_ / "devices/pci0000:00/0000:00:03.0";
    const fs::path drv = root_ / "bus/pci/drivers/virtio-pci";
    fs::create_directories(pci);
    fs::create_directories(drv);
    std::ofstream(drv / "unbind") << "";
    std::ofstream(drv / "bind") << "";
    std::ofstream(root_ / "bus/pci/drivers_probe") << "";
    fs::create_directory_symlink(drv, pci / "driver");
    fs::create_directory_symlink(root_ / "bus/pci", pci / "subsystem");

    std::atomic<bool> stopWatcher{false};
    std::thread sysfsWatcher([&]() {
        bool unboundHandled = false;
        bool boundHandled = false;
        while (!stopWatcher.load()) {
            std::error_code ec;
            if (!unboundHandled && readFile(drv / "unbind") == "0000:00:03.0") {
                fs::remove(pci / "driver", ec);
                unboundHandled = true;
            }
            if (unboundHandled && !boundHandled && readFile(drv / "bind") == "0000:00:03.0") {
                fs::create_directory_symlink(drv, pci / "driver", ec);
                boundHandled = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
    });

    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto unbindRes = channel.unbindDriver(deviceAt(pci.string()));
    ASSERT_TRUE(unbindRes.has_value()) << unbindRes.error().message;
    EXPECT_EQ(readFile(drv / "unbind"), "0000:00:03.0");
    auto list = channel.listDisabledDevices();
    ASSERT_TRUE(list.has_value());
    EXPECT_TRUE(list->empty());  // surgical: never persisted
    auto bindRes = channel.bindDriver(deviceAt(pci.string()), "virtio-pci");
    stopWatcher.store(true);
    sysfsWatcher.join();
    ASSERT_TRUE(bindRes.has_value()) << bindRes.error().message;
    EXPECT_EQ(readFile(drv / "bind"), "0000:00:03.0");
}

// ApiVersion 4: malformed arguments come back as InvalidArgs
// (org.devmgr.Error.InvalidArgs), which is what proves the new error name
// survives the real bus rather than collapsing to Io on the way home.
TEST_F(IpcRoundTripTest, InvalidModuleNameRefusedAsInvalidArgs) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.loadModule("../evil");
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::InvalidArgs);
    EXPECT_EQ(r.error().message, "invalid module name");
}

TEST_F(IpcRoundTripTest, OversizedArgumentRefusedOverTheBus) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto r = channel.loadModule(std::string(4U << 20U, 'a'));  // 4 MiB
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::InvalidArgs);
    // The daemon stayed responsive after refusing the oversized payload.
    EXPECT_TRUE(channel.snapshotList().has_value());
}

TEST_F(IpcRoundTripTest, SnapshotLifecycleRoundTripsThroughTheBus) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);

    // Disable → the pre-mutation auto snapshot (empty payload) appears.
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
    auto afterDisable = channel.snapshotList();
    ASSERT_TRUE(afterDisable.has_value()) << afterDisable.error().message;
    ASSERT_EQ(afterDisable->size(), 1U);
    const devmgr::core::SnapshotMeta autoMeta = (*afterDisable)[0];
    EXPECT_EQ(autoMeta.id.size(), 64U);
    EXPECT_FALSE(autoMeta.parent.has_value());
    EXPECT_EQ(autoMeta.trigger, devmgr::core::SnapshotTrigger::Auto);
    EXPECT_EQ(autoMeta.reason.verb, "SetDeviceEnabled");
    EXPECT_EQ(autoMeta.health, devmgr::core::SnapshotHealth::Ok);
    EXPECT_EQ(autoMeta.entryCount, 0U);

    // Manual snapshot captures the disabled state and chains onto the auto one.
    auto manualId = channel.snapshotCreate("with-disable");
    ASSERT_TRUE(manualId.has_value()) << manualId.error().message;
    auto listed = channel.snapshotList();
    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 2U);  // newest first via the HEAD chain
    EXPECT_EQ((*listed)[0].id, *manualId);
    EXPECT_EQ((*listed)[0].trigger, devmgr::core::SnapshotTrigger::Manual);
    EXPECT_EQ((*listed)[0].reason.subject, "with-disable");
    EXPECT_EQ((*listed)[0].entryCount, 1U);
    ASSERT_TRUE((*listed)[0].parent.has_value());
    EXPECT_EQ(*(*listed)[0].parent, autoMeta.id);

    // Restore the pre-disable snapshot: device re-enabled, outcome itemized.
    auto outcome = channel.snapshotRestore(autoMeta.id);
    ASSERT_TRUE(outcome.has_value()) << outcome.error().message;
    EXPECT_EQ(outcome->snapshotId, autoMeta.id);
    // The safety snapshot dedupes onto the manual one: state is unchanged
    // between the manual capture and the restore.
    EXPECT_EQ(outcome->safetySnapshotId, *manualId);
    ASSERT_EQ(outcome->items.size(), 1U);
    EXPECT_EQ(outcome->items[0].action, "re-enable");
    EXPECT_EQ(outcome->items[0].status, "ok");
    EXPECT_EQ(readFile(device_ / "authorized"), "1");
    auto disabled = channel.listDisabledDevices();
    ASSERT_TRUE(disabled.has_value());
    EXPECT_TRUE(disabled->empty());

    // Delete the manual snapshot (HEAD): the auto one survives as new HEAD.
    ASSERT_TRUE(channel.snapshotDelete(*manualId).has_value());
    auto afterDelete = channel.snapshotList();
    ASSERT_TRUE(afterDelete.has_value());
    ASSERT_EQ(afterDelete->size(), 1U);
    EXPECT_EQ((*afterDelete)[0].id, autoMeta.id);
}

TEST_F(IpcRoundTripTest, SnapshotMutationsDeniedButListStaysUnprivileged) {
    startDaemon("deny-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto created = channel.snapshotCreate("nope");
    ASSERT_FALSE(created.has_value());
    EXPECT_EQ(created.error().code, Error::Code::Permission);
    auto restored = channel.snapshotRestore("deadbeef");
    ASSERT_FALSE(restored.has_value());
    EXPECT_EQ(restored.error().code, Error::Code::Permission);
    auto deleted = channel.snapshotDelete("deadbeef");
    ASSERT_FALSE(deleted.has_value());
    EXPECT_EQ(deleted.error().code, Error::Code::Permission);
    auto listed = channel.snapshotList();  // metadata only: no authorization needed
    ASSERT_TRUE(listed.has_value()) << listed.error().message;
    EXPECT_TRUE(listed->empty());
}

// The two failures are deliberately different codes: a well-formed id that
// names nothing is NotFound; a malformed id is InvalidArgs.
TEST_F(IpcRoundTripTest, UnknownIdIsNotFoundWhileMalformedIdIsInvalidArgs) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto restored = channel.snapshotRestore("deadbeef");  // valid hex, no such snapshot
    ASSERT_FALSE(restored.has_value());
    EXPECT_EQ(restored.error().code, Error::Code::NotFound);
    auto listed = channel.snapshotList();  // spec: a refused restore takes no snapshot
    ASSERT_TRUE(listed.has_value());
    EXPECT_TRUE(listed->empty());
    auto deleted = channel.snapshotDelete("deadbeef");
    ASSERT_FALSE(deleted.has_value());
    EXPECT_EQ(deleted.error().code, Error::Code::NotFound);
    auto traversal = channel.snapshotRestore("../evil");  // path-traversal guard
    ASSERT_FALSE(traversal.has_value());
    EXPECT_EQ(traversal.error().code, Error::Code::InvalidArgs);
    EXPECT_EQ(traversal.error().message, "invalid snapshot id");
}

// --- ApiVersion 4: SnapshotDiff ----------------------------------------------

TEST_F(IpcRoundTripTest, DiffBetweenTwoSnapshotsNamesTheChangedDevice) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    // Disabling takes the pre-mutation auto snapshot (device still enabled);
    // the manual one that follows captures the disabled state.
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
    auto before = channel.snapshotList();
    ASSERT_TRUE(before.has_value()) << before.error().message;
    ASSERT_EQ(before->size(), 1U);
    const std::string enabledEra = (*before)[0].id;
    auto disabledEra = channel.snapshotCreate("disabled-era");
    ASSERT_TRUE(disabledEra.has_value()) << disabledEra.error().message;

    auto diff = channel.snapshotDiff(enabledEra, *disabledEra);
    ASSERT_TRUE(diff.has_value()) << diff.error().message;
    EXPECT_EQ(diff->baseId, enabledEra);
    EXPECT_EQ(diff->targetId, *disabledEra);
    ASSERT_EQ(diff->entries.size(), 1U);
    EXPECT_EQ(diff->entries[0].kind, devmgr::core::kDiffKindDevice);
    EXPECT_EQ(diff->entries[0].before, devmgr::core::kDiffStateEnabled);
    EXPECT_EQ(diff->entries[0].after, "disabled (authorized)");
    EXPECT_FALSE(diff->identical());

    // Same snapshot on both sides: the explicit no-differences result.
    auto same = channel.snapshotDiff(enabledEra, enabledEra);
    ASSERT_TRUE(same.has_value()) << same.error().message;
    EXPECT_TRUE(same->identical());
}

TEST_F(IpcRoundTripTest, DiffAgainstLiveStateIsWhatARestoreWouldChange) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
    auto listed = channel.snapshotList();
    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 1U);
    const std::string enabledEra = (*listed)[0].id;  // captured before the disable

    // Empty target = live state, which currently has the device disabled.
    auto preview = channel.snapshotDiff(enabledEra, "");
    ASSERT_TRUE(preview.has_value()) << preview.error().message;
    EXPECT_TRUE(preview->targetId.empty());
    ASSERT_EQ(preview->entries.size(), 1U);
    EXPECT_EQ(preview->entries[0].after, "disabled (authorized)");

    // After restoring, live state matches the snapshot again: nothing to show.
    ASSERT_TRUE(channel.snapshotRestore(enabledEra).has_value());
    auto converged = channel.snapshotDiff(enabledEra, "");
    ASSERT_TRUE(converged.has_value()) << converged.error().message;
    EXPECT_TRUE(converged->identical());
}

TEST_F(IpcRoundTripTest, DiffRefusesCorruptSnapshotsAndMalformedIds) {
    startDaemon("allow-all");
    std::string victim;
    {
        DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
        // A payload with content to tamper with: the disabled entry's serial.
        ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
        auto created = channel.snapshotCreate("victim");
        ASSERT_TRUE(created.has_value()) << created.error().message;
        victim = *created;
    }
    stopDaemon();
    // Edit the payload without updating the id: the content hash no longer
    // matches, so the store quarantines the file and reads fail with Io.
    const fs::path file = root_ / "state/snapshots" / (victim + ".json");
    ASSERT_TRUE(fs::exists(file));
    std::string contents;
    {
        std::ifstream in(file);
        contents.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const auto pos = contents.find("IPCSER");
    ASSERT_NE(pos, std::string::npos);
    contents.replace(pos, 6, "EVLSER");
    std::ofstream(file, std::ios::trunc) << contents;

    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto corrupt = channel.snapshotDiff(victim, "");
    ASSERT_FALSE(corrupt.has_value());
    EXPECT_EQ(corrupt.error().code, Error::Code::Io);

    auto unknown = channel.snapshotDiff("deadbeef", "");  // valid hex, no such id
    ASSERT_FALSE(unknown.has_value());
    EXPECT_EQ(unknown.error().code, Error::Code::NotFound);

    auto malformed = channel.snapshotDiff("../evil", "");
    ASSERT_FALSE(malformed.has_value());
    EXPECT_EQ(malformed.error().code, Error::Code::InvalidArgs);
    auto malformedTarget = channel.snapshotDiff("deadbeef", "../evil");
    ASSERT_FALSE(malformedTarget.has_value());
    EXPECT_EQ(malformedTarget.error().code, Error::Code::InvalidArgs);
}

TEST_F(IpcRoundTripTest, DiffNeedsNoAuthorizationJustLikeList) {
    startDaemon("allow-all");
    std::string id;
    {
        DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
        auto created = channel.snapshotCreate("pre-lockdown");
        ASSERT_TRUE(created.has_value()) << created.error().message;
        id = *created;
    }
    stopDaemon();
    startDaemon("deny-all");  // every polkit check now refuses

    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto restore = channel.snapshotRestore(id);
    ASSERT_FALSE(restore.has_value());
    EXPECT_EQ(restore.error().code, Error::Code::Permission);
    // Read parity with List: previewing a restore must never prompt.
    auto diff = channel.snapshotDiff(id, "");
    ASSERT_TRUE(diff.has_value()) << diff.error().message;
    EXPECT_TRUE(diff->identical());
}

TEST_F(IpcRoundTripTest, RestorePartialConvergenceReportsGuardRefusal) {
    startDaemon("allow-all");
    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    // Disable while harmless, capture that state manually, then re-enable.
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
    auto snapId = channel.snapshotCreate("disabled-era");
    ASSERT_TRUE(snapId.has_value()) << snapId.error().message;
    ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), true).has_value());

    // The device now hosts the root filesystem's disk: the restore's re-apply
    // must be guard-refused — as an outcome ITEM, with the verb succeeding.
    const fs::path block = device_ / "1-4:1.0/host7/block/sdb";
    fs::create_directories(block);
    fs::create_directories(root_ / "class/block");
    fs::create_directory_symlink(block, root_ / "class/block/sdb");
    fs::create_directories(root_ / "dev");
    std::ofstream(root_ / "dev/sdb") << "";
    std::ofstream(root_ / "mounts") << (root_ / "dev/sdb").string() + " / ext4 rw 0 0\n";

    auto outcome = channel.snapshotRestore(*snapId);
    ASSERT_TRUE(outcome.has_value()) << outcome.error().message;
    EXPECT_EQ(outcome->snapshotId, *snapId);
    EXPECT_FALSE(outcome->safetySnapshotId.empty());
    ASSERT_EQ(outcome->items.size(), 1U);
    EXPECT_EQ(outcome->items[0].action, "re-apply-disable");
    EXPECT_EQ(outcome->items[0].status, "guard-refused");
    EXPECT_EQ(outcome->items[0].detail, "backs the root filesystem");
    EXPECT_EQ(readFile(device_ / "authorized"), "1");  // refusal is never bypassed
}

// --- Recovery CLI end-to-end (snapshot-cli spec) ------------------------------

TEST_F(IpcRoundTripTest, CliExitsFourWhenDaemonUnreachable) {
    // No daemon on the private bus: every verb must exit 4 naming the bus error.
    EXPECT_EQ(runCli("snapshot list").code, 4);
    EXPECT_EQ(runCli("snapshot create").code, 4);
    EXPECT_EQ(runCli("snapshot restore deadbeef").code, 4);
}

TEST_F(IpcRoundTripTest, CliSnapshotVerbsRoundTripThroughTheBus) {
    startDaemon("allow-all");

    // create prints the new full id and exits 0.
    auto created = runCli("snapshot create --label cli-made");
    ASSERT_EQ(created.code, 0) << created.out;
    const std::string id = trimmed(created.out);
    ASSERT_EQ(id.size(), 64U);

    // list (human) shows the short id; --json carries the full id.
    auto human = runCli("snapshot list");
    EXPECT_EQ(human.code, 0);
    EXPECT_NE(human.out.find(id.substr(0, 12)), std::string::npos);
    auto asJson = runCli("snapshot list --json");
    EXPECT_EQ(asJson.code, 0);
    EXPECT_NE(asJson.out.find(id), std::string::npos);

    // restore accepts a unique prefix and reports the outcome; exit 0.
    auto restored = runCli("snapshot restore " + id.substr(0, 12));
    EXPECT_EQ(restored.code, 0) << restored.out;
    EXPECT_NE(restored.out.find("restored " + id.substr(0, 12)), std::string::npos);

    // delete accepts a unique prefix; the store is empty afterwards.
    auto deleted = runCli("snapshot delete " + id.substr(0, 12));
    EXPECT_EQ(deleted.code, 0) << deleted.out;
    auto empty = runCli("snapshot list");
    EXPECT_EQ(empty.code, 0);
    EXPECT_NE(empty.out.find("(no snapshots)"), std::string::npos);
}

TEST_F(IpcRoundTripTest, InvalidStateJsonStartsDegradedKeepsReadsAndRefusesMutations) {
    // Seed two stored snapshots while healthy so we can exercise SnapshotList
    // and stored-vs-stored SnapshotDiff after entering degraded mode.
    startDaemon("allow-all");
    std::string snapA;
    std::string snapB;
    {
        DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
        auto createdA = channel.snapshotCreate("pre-degrade-a");
        ASSERT_TRUE(createdA.has_value()) << createdA.error().message;
        snapA = *createdA;
        ASSERT_TRUE(channel.setDeviceEnabled(deviceAt(device_.string()), false).has_value());
        auto createdB = channel.snapshotCreate("pre-degrade-b");
        ASSERT_TRUE(createdB.has_value()) << createdB.error().message;
        snapB = *createdB;
    }
    stopDaemon();

    const fs::path stateFile = root_ / "state/state.json";
    {
        std::ofstream out(stateFile, std::ios::binary | std::ios::trunc);
        out << "{\"garbage";
    }

    // Daemon must start, own org.devmgr.Manager1, and respond NotFound to the
    // fixture's readiness probe (path validation runs before degraded refusal).
    startDaemon("allow-all");

    // File must remain byte-identical with zero .bad-* siblings.
    EXPECT_EQ(readFile(stateFile), "{\"garbage");
    for (const auto& entry : fs::directory_iterator(root_ / "state")) {
        EXPECT_EQ(entry.path().filename().string().find(".bad-"), std::string::npos)
            << entry.path();
    }

    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    auto disabled = channel.listDisabledDevices();
    ASSERT_FALSE(disabled.has_value());
    EXPECT_EQ(disabled.error().code, Error::Code::Io);
    EXPECT_NE(disabled.error().message.find("state.json could not be loaded"), std::string::npos);

    auto mut = channel.setDeviceEnabled(deviceAt(device_.string()), true);
    ASSERT_FALSE(mut.has_value());
    EXPECT_EQ(mut.error().code, Error::Code::Io);

    auto liveDiff = channel.snapshotDiff(snapA, "");
    ASSERT_FALSE(liveDiff.has_value());
    EXPECT_EQ(liveDiff.error().code, Error::Code::Io);

    auto list = channel.snapshotList();
    ASSERT_TRUE(list.has_value()) << list.error().message;
    EXPECT_GE(list->size(), 2U);

    auto storedDiff = channel.snapshotDiff(snapA, snapB);
    ASSERT_TRUE(storedDiff.has_value()) << storedDiff.error().message;
    EXPECT_FALSE(storedDiff->identical());

    // CLI maps read verbs to exit 0 and degraded refusals to exit 5 (not 4).
    EXPECT_EQ(runCli("snapshot list").code, 0);
    EXPECT_EQ(runCli("snapshot diff " + snapA.substr(0, 12) + " " + snapB.substr(0, 12)).code, 0);
    EXPECT_EQ(runCli("snapshot diff " + snapA.substr(0, 12)).code, 5);
    EXPECT_EQ(runCli("snapshot create --label blocked").code, 5);
    EXPECT_EQ(runCli("snapshot restore " + snapA.substr(0, 12)).code, 5);
    EXPECT_EQ(runCli("snapshot delete " + snapA.substr(0, 12)).code, 5);
}

TEST_F(IpcRoundTripTest, ReadDeviceLogsRoundTripsThroughDbusApiVersion5) {
    const fs::path kmsgFile = root_ / "kmsg.fixture";
    {
        std::ofstream out(kmsgFile);
        out << "6,50,1000000,-;unrelated pci msg\n"
               " SUBSYSTEM=pci\n"
               " DEVICE=+pci:0000:00:00.0\n"
               "4,51,2000000,-;usb reset warning\n"
               " SUBSYSTEM=usb\n"
               " DEVICE=+usb:1-4\n"
               "6,52,3000000,-;usb ready\n"
               " SUBSYSTEM=usb\n"
               " DEVICE=+usb:1-4\n";
    }
    startDaemon("allow-all", kmsgFile.string());

    DbusPrivilegedChannel channel(DbusPrivilegedChannel::Bus::Session);
    const auto reply = channel.readDeviceLogs(
        device_.string(), devmgr::core::KernelLogQuery{.fromStart = true, .limit = 10}, true);
    ASSERT_TRUE(reply.has_value()) << reply.error().message;
    ASSERT_EQ(reply->records.size(), 2U);
    EXPECT_EQ(reply->records[0].seq, 51ULL);
    EXPECT_EQ(reply->records[0].text, "usb reset warning");
    EXPECT_EQ(reply->records[1].seq, 52ULL);
    EXPECT_EQ(reply->records[1].text, "usb ready");
    ASSERT_TRUE(reply->meta.nextSeq.has_value());
    EXPECT_EQ(*reply->meta.nextSeq, 52ULL);
    EXPECT_EQ(reply->meta.firstAvailableSeq, 50ULL);
    EXPECT_FALSE(reply->meta.lost);
    EXPECT_FALSE(reply->meta.truncated);

    // B3 rejection over D-Bus: /sys/devices/virtual/... must fail with NotFound.
    const fs::path virt = root_ / "devices/virtual/net/lo";
    fs::create_directories(virt);
    const auto rejected = channel.readDeviceLogs(
        virt.string(), devmgr::core::KernelLogQuery{.fromStart = true, .limit = 10}, true);
    ASSERT_FALSE(rejected.has_value());
    EXPECT_EQ(rejected.error().code, Error::Code::NotFound);

    // Empty kmsg initial scan omits next_seq over the wire and deserializes as nullopt.
    stopDaemon();
    {
        std::ofstream out(kmsgFile, std::ios::trunc);
    }
    startDaemon("allow-all", kmsgFile.string());
    const auto emptyReply = channel.readDeviceLogs(
        device_.string(), devmgr::core::KernelLogQuery{.fromStart = true, .limit = 10}, true);
    ASSERT_TRUE(emptyReply.has_value()) << emptyReply.error().message;
    EXPECT_TRUE(emptyReply->records.empty());
    EXPECT_FALSE(emptyReply->meta.nextSeq.has_value());
}
