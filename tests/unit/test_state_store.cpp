#include <gtest/gtest.h>
#include <sys/stat.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "devmgr/daemon/request_validation.hpp"
#include "devmgr/daemon/state_store.hpp"
#include "support/without_dac.hpp"

namespace fs = std::filesystem;
using devmgr::core::DeviceKey;
using devmgr::core::DisabledDeviceEntry;
using devmgr::core::Error;
using devmgr::daemon::StateStore;
using devmgr::daemon::WriteOutcome;

namespace {
DisabledDeviceEntry entry(std::string serial, std::string position) {
    return DisabledDeviceEntry{.key = DeviceKey{.bus = "usb",
                                                .vendorId = "046d",
                                                .productId = "c52b",
                                                .serial = std::move(serial),
                                                .position = std::move(position)},
                               .mechanism = "authorized",
                               .lastDriver = "",
                               .lastSysfsPath = "/sys/devices/pci0000:00/usb2/2-1",
                               .disabledAtUtc = 1780000000,
                               .guardSuspended = false};
}
}  // namespace

class StateStoreTest : public ::testing::Test {
   protected:
    fs::path dir_;
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("devmgr-store-" +
                std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        if (fs::exists(dir_, ec)) {
            fs::permissions(dir_, fs::perms::owner_all, fs::perm_options::replace, ec);
            for (const auto& e : fs::directory_iterator(dir_, ec)) {
                fs::permissions(e.path(), fs::perms::owner_all, fs::perm_options::replace, ec);
            }
        }
        fs::remove_all(dir_, ec);
    }

    [[nodiscard]] std::string dir() const { return dir_.string(); }
    void writeStateFile(const std::string& contents) const {
        fs::create_directories(dir_);
        std::ofstream(dir_ / "state.json", std::ios::binary | std::ios::trunc) << contents;
    }
    [[nodiscard]] std::string readStateFile() const {
        std::ifstream in(dir_ / "state.json", std::ios::binary);
        std::ostringstream out;
        out << in.rdbuf();
        return out.str();
    }
    // Counts directory entries whose filename starts with `prefix`.
    [[nodiscard]] int countFilesMatching(const std::string& prefix) const {
        std::error_code ec;
        if (!fs::exists(dir_, ec)) return 0;
        int n = 0;
        for (const auto& e : fs::directory_iterator(dir_))
            if (e.path().filename().string().starts_with(prefix)) ++n;
        return n;
    }
};

TEST_F(StateStoreTest, RoundTripsEntriesAcrossInstances) {
    {
        StateStore store(dir_.string());
        ASSERT_TRUE(store.load().has_value());
        ASSERT_TRUE(store.upsert(entry("AB12", "2-1")).toResult().has_value());
    }
    StateStore reloaded(dir_.string());
    ASSERT_TRUE(reloaded.load().has_value());
    ASSERT_EQ(reloaded.entries().size(), 1U);
    EXPECT_EQ(reloaded.entries()[0], entry("AB12", "2-1"));
}

TEST_F(StateStoreTest, UpsertReplacesSameKeyAndRemoveDeletes) {
    StateStore store(dir_.string());
    ASSERT_TRUE(store.load().has_value());
    auto e = entry("AB12", "2-1");
    ASSERT_TRUE(store.upsert(e).toResult().has_value());
    e.mechanism = "unbind";
    ASSERT_TRUE(store.upsert(e).toResult().has_value());
    ASSERT_EQ(store.entries().size(), 1U);
    EXPECT_EQ(store.entries()[0].mechanism, "unbind");
    ASSERT_TRUE(store.remove(e.key).toResult().has_value());
    EXPECT_TRUE(store.entries().empty());
}

TEST_F(StateStoreTest, CorruptFileFailsLoadAndIsLeftInPlace) {
    writeStateFile("{not json");
    StateStore store(dir_.string());
    auto loaded = store.load();
    ASSERT_FALSE(loaded.has_value());
    EXPECT_EQ(loaded.error().code, Error::Code::Io);
    EXPECT_NE(loaded.error().message.find("state.json"), std::string::npos);
    EXPECT_TRUE(store.entries().empty());
    EXPECT_EQ(readStateFile(), "{not json");
    EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
}

TEST_F(StateStoreTest, EntryLevelCorruptFileFailsLoadAndIsLeftInPlace) {
    const std::string raw = R"({"version":1,"entries":[42]})";
    writeStateFile(raw);
    StateStore store(dir_.string());
    auto loaded = store.load();
    ASSERT_FALSE(loaded.has_value());
    EXPECT_EQ(loaded.error().code, Error::Code::Io);
    EXPECT_TRUE(store.entries().empty());
    EXPECT_EQ(readStateFile(), raw);
    EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
}

TEST_F(StateStoreTest, GuardSuspensionAndPathUpdatesPersist) {
    StateStore store(dir_.string());
    ASSERT_TRUE(store.load().has_value());
    const auto e = entry("AB12", "2-1");
    ASSERT_TRUE(store.upsert(e).toResult().has_value());
    ASSERT_TRUE(store.setGuardSuspended(e.key, true).toResult().has_value());
    ASSERT_TRUE(store.setLastSysfsPath(e.key, "/sys/new/path").toResult().has_value());
    const auto missingGuard = store.setGuardSuspended(entry("MISSING", "9-9").key, true);
    EXPECT_EQ(missingGuard.kind, WriteOutcome::Kind::NotWritten);
    EXPECT_EQ(missingGuard.error.code, Error::Code::NotFound);
    const auto missingPath = store.setLastSysfsPath(entry("MISSING", "9-9").key, "/sys/x");
    EXPECT_EQ(missingPath.kind, WriteOutcome::Kind::NotWritten);
    EXPECT_EQ(missingPath.error.code, Error::Code::NotFound);
    StateStore reloaded(dir_.string());
    ASSERT_TRUE(reloaded.load().has_value());
    EXPECT_TRUE(reloaded.entries()[0].guardSuspended);
    EXPECT_EQ(reloaded.entries()[0].lastSysfsPath, "/sys/new/path");
}

TEST_F(StateStoreTest, NullEntriesArrayFailsLoad) {
    const std::string raw = R"({"version":1,"entries":null})";
    writeStateFile(raw);
    StateStore store(dir());
    auto loaded = store.load();
    ASSERT_FALSE(loaded.has_value());
    EXPECT_EQ(loaded.error().code, Error::Code::Io);
    EXPECT_TRUE(store.entries().empty());
    EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
    EXPECT_TRUE(fs::exists(dir_ / "state.json"));
    EXPECT_EQ(readStateFile(), raw);
}

TEST_F(StateStoreTest, FailedLoadNeverCreatesBadFiles) {
    writeStateFile("not json at all");
    StateStore store(dir());
    ASSERT_FALSE(store.load().has_value());
    writeStateFile(R"({"entries":null})");
    ASSERT_FALSE(store.load().has_value());
    EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
}

TEST_F(StateStoreTest, UnreadableStateFileFailsLoadWithoutQuarantine) {
    // Directory in place of state.json
    fs::create_directories(dir_ / "state.json");
    {
        StateStore store(dir());
        auto loaded = store.load();
        ASSERT_FALSE(loaded.has_value());
        EXPECT_EQ(loaded.error().code, Error::Code::Io);
        EXPECT_TRUE(fs::is_directory(dir_ / "state.json"));
        EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
    }
    fs::remove_all(dir_ / "state.json");

    // Mode 000 under runWithoutDac -> Io naming state.json, file untouched.
    writeStateFile(R"({"version":1,"entries":[]})");
    ASSERT_EQ(::chmod((dir_ / "state.json").c_str(), 0000), 0);
    const int rc = devmgr::test::runWithoutDac([this]() -> int {
        StateStore store(dir());
        auto loaded = store.load();
        if (loaded.has_value()) return 2;
        if (loaded.error().code != Error::Code::Io) return 3;
        if (loaded.error().message.find("state.json") == std::string::npos) return 4;
        if (countFilesMatching("state.json.bad") != 0) return 5;
        return 0;
    });
    EXPECT_EQ(rc, 0);
}

TEST_F(StateStoreTest, OversizedStateFileFailsLoadAndOversizedWriteIsRefused) {
    writeStateFile(std::string(devmgr::daemon::validation::kJsonMaxBytes + 1U, ' '));
    {
        StateStore store(dir());
        auto loaded = store.load();
        ASSERT_FALSE(loaded.has_value());
        EXPECT_EQ(loaded.error().code, Error::Code::Io);
        EXPECT_NE(loaded.error().message.find("limit"), std::string::npos);
        EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
    }
    fs::remove(dir_ / "state.json");

    StateStore store(dir());
    ASSERT_TRUE(store.load().has_value());
    auto big = entry(std::string(devmgr::daemon::validation::kJsonMaxBytes, 'S'), "2-1");
    auto res = store.upsert(big);
    EXPECT_EQ(res.kind, WriteOutcome::Kind::NotWritten);
    EXPECT_TRUE(store.entries().empty());
}

TEST_F(StateStoreTest, UnsupportedOrInvalidVersionFailsLoadWithoutQuarantine) {
    for (const std::string& body : {std::string(R"({"version":2,"entries":[]})"),
                                    std::string(R"({"version":0,"entries":[]})"),
                                    std::string(R"({"version":"1","entries":[]})"),
                                    std::string(R"({"version":4294967297,"entries":[]})"),
                                    std::string(R"({"entries":[]})")}) {
        writeStateFile(body);
        StateStore store(dir());
        auto loaded = store.load();
        ASSERT_FALSE(loaded.has_value()) << body;
        EXPECT_EQ(loaded.error().code, Error::Code::Io) << body;
        EXPECT_EQ(readStateFile(), body);
        EXPECT_EQ(countFilesMatching("state.json.bad"), 0);
    }
}

TEST_F(StateStoreTest, FailedSaveLeavesMemoryUnchangedAcrossAllMutators) {
    StateStore store(dir());
    ASSERT_TRUE(store.load().has_value());
    const auto e1 = entry("AB12", "2-1");
    ASSERT_TRUE(store.upsert(e1).toResult().has_value());

    // Block every atomic write with a directory at state.json.tmp.
    fs::create_directories(dir_ / "state.json.tmp");

    auto e2 = entry("CD34", "2-2");
    EXPECT_EQ(store.upsert(e2).kind, WriteOutcome::Kind::NotWritten);
    ASSERT_EQ(store.entries().size(), 1U);
    EXPECT_EQ(store.entries()[0], e1);

    EXPECT_EQ(store.remove(e1.key).kind, WriteOutcome::Kind::NotWritten);
    ASSERT_EQ(store.entries().size(), 1U);
    EXPECT_EQ(store.entries()[0], e1);

    EXPECT_EQ(store.replaceAll({}).kind, WriteOutcome::Kind::NotWritten);
    ASSERT_EQ(store.entries().size(), 1U);
    EXPECT_EQ(store.entries()[0], e1);

    EXPECT_EQ(store.setGuardSuspended(e1.key, true).kind, WriteOutcome::Kind::NotWritten);
    EXPECT_FALSE(store.entries()[0].guardSuspended);

    EXPECT_EQ(store.setLastSysfsPath(e1.key, "/sys/changed").kind, WriteOutcome::Kind::NotWritten);
    EXPECT_EQ(store.entries()[0].lastSysfsPath, e1.lastSysfsPath);
}

TEST_F(StateStoreTest, FindForMatchesBySerialTupleOrLastPath) {
    StateStore store(dir_.string());
    ASSERT_TRUE(store.load().has_value());
    ASSERT_TRUE(store.upsert(entry("AB12", "2-1")).toResult().has_value());
    devmgr::core::Device d;
    d.bus = devmgr::core::BusType::Usb;
    d.vendorId = "046d";
    d.productId = "c52b";
    d.serial = "AB12";
    d.nativeId = "/sys/devices/pci0000:00/usb1/1-9";  // different port: serial tier wins
    ASSERT_TRUE(store.findFor(d).has_value());
    d.serial = "OTHER";
    EXPECT_FALSE(store.findFor(d).has_value());
    d.nativeId = "/sys/devices/pci0000:00/usb2/2-1";  // lastSysfsPath fallback
    EXPECT_TRUE(store.findFor(d).has_value());
}

TEST_F(StateStoreTest, FailedLoadEntersDegradedModeAndBlocksAllMutators) {
    const fs::path file = dir_ / "state.json";
    writeStateFile("{\"corrupt");

    StateStore store(dir());
    auto loaded = store.load();
    ASSERT_FALSE(loaded.has_value());
    EXPECT_TRUE(store.isDegraded());
    ASSERT_TRUE(store.loadError().has_value());
    EXPECT_NE(store.degradedError().message.find("state.json could not be loaded"),
              std::string::npos);
    EXPECT_NE(store.degradedError().message.find("restart devmgrd"), std::string::npos);

    const auto e = entry("AB12", "2-1");
    EXPECT_EQ(store.upsert(e).kind, WriteOutcome::Kind::NotWritten);
    EXPECT_EQ(store.upsert(e).error.code, Error::Code::Io);
    EXPECT_EQ(store.remove(e.key).kind, WriteOutcome::Kind::NotWritten);
    EXPECT_EQ(store.replaceAll({e}).kind, WriteOutcome::Kind::NotWritten);
    EXPECT_EQ(store.setGuardSuspended(e.key, true).error.code, Error::Code::Io);
    EXPECT_EQ(store.setLastSysfsPath(e.key, "/sys/x").error.code, Error::Code::Io);
    EXPECT_TRUE(store.entries().empty());
    // File on disk must remain byte-for-byte untouched.
    EXPECT_EQ(readStateFile(), "{\"corrupt");

    // A later successful reload clears degraded state.
    fs::remove(file);
    ASSERT_TRUE(store.load().has_value());
    EXPECT_FALSE(store.isDegraded());
    EXPECT_FALSE(store.loadError().has_value());
}

TEST_F(StateStoreTest, LoadCleansStaleStateTmpFileButPreservesDirectory) {
    fs::create_directories(dir_);
    {
        std::ofstream out(dir_ / "state.json.tmp");
        out << "{partial";
    }
    {
        std::ofstream out(dir_ / "other.tmp");
        out << "unrelated";
    }
    ASSERT_TRUE(fs::exists(dir_ / "state.json.tmp"));
    ASSERT_TRUE(fs::exists(dir_ / "other.tmp"));
    StateStore store(dir());
    ASSERT_TRUE(store.load().has_value());
    EXPECT_FALSE(fs::exists(dir_ / "state.json.tmp"));
    EXPECT_TRUE(fs::exists(dir_ / "other.tmp"));

    // A directory at state.json.tmp is never removed by cleanup.
    fs::create_directories(dir_ / "state.json.tmp");
    ASSERT_TRUE(store.load().has_value());
    EXPECT_TRUE(fs::is_directory(dir_ / "state.json.tmp"));
}
