#include <gtest/gtest.h>
#include <sys/stat.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "devmgr/daemon/request_validation.hpp"
#include "devmgr/daemon/snapshot_store.hpp"
#include "support/without_dac.hpp"

namespace fs = std::filesystem;
using devmgr::core::DeviceKey;
using devmgr::core::DisabledDeviceEntry;
using devmgr::core::Error;
using devmgr::core::SnapshotHealth;
using devmgr::core::SnapshotPayload;
using devmgr::core::SnapshotReason;
using devmgr::core::SnapshotTrigger;
using devmgr::daemon::JsonSnapshotStore;

namespace {
SnapshotPayload payloadWith(const std::string& serial) {
    SnapshotPayload p;
    p.entries.push_back(DisabledDeviceEntry{.key = DeviceKey{.bus = "usb",
                                                             .vendorId = "046d",
                                                             .productId = "c52b",
                                                             .serial = serial,
                                                             .position = "2-1"},
                                            .mechanism = "authorized",
                                            .lastDriver = "usbhid",
                                            .lastSysfsPath = "/sys/devices/pci0000:00/usb2/2-1",
                                            .disabledAtUtc = 1780000000,
                                            .guardSuspended = false});
    p.modprobeFiles["devmgr-blacklist.conf"] = "blacklist pcspkr\n";
    return p;
}
}  // namespace

class JsonSnapshotStoreTest : public ::testing::Test {
   protected:
    fs::path dir_;
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("devmgr-snapstore-" +
                std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        if (fs::exists(dir_, ec)) {
            fs::permissions(dir_, fs::perms::owner_all, fs::perm_options::replace, ec);
            for (const auto& entry : fs::directory_iterator(dir_, ec)) {
                fs::permissions(entry.path(), fs::perms::owner_all, fs::perm_options::replace, ec);
            }
        }
        fs::remove_all(dir_, ec);
    }

    [[nodiscard]] JsonSnapshotStore store() const { return JsonSnapshotStore(dir_.string()); }
    [[nodiscard]] std::string fileContents(const std::string& name) const {
        std::ifstream in(dir_ / name);
        std::ostringstream out;
        out << in.rdbuf();
        return out.str();
    }
    // Counts directory entries whose filename contains `needle`.
    [[nodiscard]] int countFilesContaining(const std::string& needle) const {
        int n = 0;
        for (const auto& e : fs::directory_iterator(dir_))
            if (e.path().filename().string().find(needle) != std::string::npos) ++n;
        return n;
    }
};

TEST_F(JsonSnapshotStoreTest, EmptyStoreHasNoHeadAndEmptyList) {
    auto s = store();
    auto head = s.head();
    ASSERT_TRUE(head.has_value());
    EXPECT_FALSE(head->has_value());
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    EXPECT_TRUE(list->empty());
    auto missing = s.read("deadbeef");
    ASSERT_FALSE(missing.has_value());
    EXPECT_EQ(missing.error().code, Error::Code::NotFound);
}

TEST_F(JsonSnapshotStoreTest, RoundTripFidelity) {
    auto s = store();
    const auto payload = payloadWith("AB12");
    auto id = s.put(payload, SnapshotTrigger::Manual, {"", "before experiment"}, 1780000100);
    ASSERT_TRUE(id.has_value());
    EXPECT_EQ(id->size(), 64u);

    auto snap = s.read(*id);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->payload, payload);
    EXPECT_EQ(snap->meta.id, *id);
    EXPECT_FALSE(snap->meta.parent.has_value());
    EXPECT_EQ(snap->meta.createdAtUtc, 1780000100);
    EXPECT_EQ(snap->meta.trigger, SnapshotTrigger::Manual);
    EXPECT_EQ(snap->meta.reason.subject, "before experiment");
    EXPECT_EQ(snap->meta.health, SnapshotHealth::Ok);
    EXPECT_EQ(snap->meta.entryCount, 1u);
    EXPECT_EQ(snap->meta.modprobeFileCount, 1u);

    auto head = s.head();
    ASSERT_TRUE(head.has_value());
    EXPECT_EQ(*head, *id);
}

TEST_F(JsonSnapshotStoreTest, ChainContinuityAcrossThreeSnapshots) {
    auto s = store();
    auto id1 = s.put(payloadWith("A"), SnapshotTrigger::Auto, {"SetDeviceEnabled", "d1"}, 100);
    auto id2 = s.put(payloadWith("B"), SnapshotTrigger::Auto, {"SetDeviceEnabled", "d2"}, 200);
    auto id3 = s.put(payloadWith("C"), SnapshotTrigger::Auto, {"SetDeviceEnabled", "d3"}, 300);
    ASSERT_TRUE(id1 && id2 && id3);

    auto head = s.head();
    ASSERT_TRUE(head.has_value());
    EXPECT_EQ(*head, *id3);
    auto s3 = s.read(*id3);
    auto s2 = s.read(*id2);
    auto s1 = s.read(*id1);
    ASSERT_TRUE(s3 && s2 && s1);
    EXPECT_EQ(s3->meta.parent, *id2);
    EXPECT_EQ(s2->meta.parent, *id1);
    EXPECT_FALSE(s1->meta.parent.has_value());

    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 3u);
    EXPECT_EQ((*list)[0].id, *id3);  // newest first
    EXPECT_EQ((*list)[1].id, *id2);
    EXPECT_EQ((*list)[2].id, *id1);
}

TEST_F(JsonSnapshotStoreTest, TornWriteLeavesNoVisibleSnapshot) {
    auto s = store();
    auto id = s.put(payloadWith("A"), SnapshotTrigger::Auto, {"v", "s"}, 100);
    ASSERT_TRUE(id.has_value());
    // Simulate a crash after the tmp file was written but before rename.
    std::ofstream(dir_ / "0123456789abcdef.json.tmp") << "{ partial garbage";

    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 1u);
    EXPECT_EQ((*list)[0].id, *id);
    auto head = s.head();
    ASSERT_TRUE(head.has_value());
    EXPECT_EQ(*head, *id);
}

TEST_F(JsonSnapshotStoreTest, TamperedSnapshotQuarantinedAndListedCorrupt) {
    auto s = store();
    auto good = s.put(payloadWith("GOOD"), SnapshotTrigger::Auto, {"v", "s1"}, 100);
    auto bad = s.put(payloadWith("BAD"), SnapshotTrigger::Auto, {"v", "s2"}, 200);
    ASSERT_TRUE(good && bad);

    // Tamper the payload without updating the id.
    const std::string name = *bad + ".json";
    auto contents = fileContents(name);
    const auto pos = contents.find("BAD");
    ASSERT_NE(pos, std::string::npos);
    contents.replace(pos, 3, "EVL");
    std::ofstream(dir_ / name, std::ios::trunc) << contents;

    auto snap = s.read(*bad);
    ASSERT_FALSE(snap.has_value());
    EXPECT_EQ(snap.error().code, Error::Code::Io);
    EXPECT_NE(snap.error().message.find(".bad-"), std::string::npos);
    EXPECT_FALSE(fs::exists(dir_ / name));        // moved aside...
    EXPECT_EQ(countFilesContaining(".bad-"), 1);  // ...never deleted

    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 2u);
    EXPECT_EQ((*list)[0].health, SnapshotHealth::Corrupt);  // off-chain corrupt follows chain?
    // Re-read after quarantine still tells the corrupt story, not NotFound.
    auto again = s.read(*bad);
    ASSERT_FALSE(again.has_value());
    EXPECT_EQ(again.error().code, Error::Code::Io);
}

TEST_F(JsonSnapshotStoreTest, FutureFormatVersionListedUnsupportedAndUntouched) {
    auto s = store();
    const std::string id(64, 'f');
    std::ofstream(dir_ / (id + ".json"))
        << R"({"formatVersion": 2, "id": ")" << id
        << R"(", "parent": null, "createdAtUtc": 42, "trigger": "auto",)"
        << R"( "reason": {"verb": "v", "subject": "s"}, "payload": {"whatever": true}})";

    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 1u);
    EXPECT_EQ((*list)[0].health, SnapshotHealth::Unsupported);
    EXPECT_EQ((*list)[0].id, id);

    auto snap = s.read(id);
    ASSERT_FALSE(snap.has_value());
    EXPECT_EQ(snap.error().code, Error::Code::Unsupported);
    auto removed = s.remove(id);
    ASSERT_FALSE(removed.has_value());
    EXPECT_EQ(removed.error().code, Error::Code::Unsupported);
    EXPECT_TRUE(fs::exists(dir_ / (id + ".json")));  // MUST NOT delete or quarantine
    EXPECT_EQ(countFilesContaining(".bad-"), 0);
}

TEST_F(JsonSnapshotStoreTest, DeleteHeadMovesHeadToParent) {
    auto s = store();
    auto id1 = s.put(payloadWith("A"), SnapshotTrigger::Auto, {"v", "s1"}, 100);
    auto id2 = s.put(payloadWith("B"), SnapshotTrigger::Auto, {"v", "s2"}, 200);
    ASSERT_TRUE(id1 && id2);

    ASSERT_TRUE(s.remove(*id2).has_value());
    auto head = s.head();
    ASSERT_TRUE(head.has_value());
    EXPECT_EQ(*head, *id1);
    EXPECT_FALSE(fs::exists(dir_ / (*id2 + ".json")));

    // A subsequent create chains from the moved HEAD.
    auto id3 = s.put(payloadWith("C"), SnapshotTrigger::Auto, {"v", "s3"}, 300);
    ASSERT_TRUE(id3.has_value());
    auto s3 = s.read(*id3);
    ASSERT_TRUE(s3.has_value());
    EXPECT_EQ(s3->meta.parent, *id1);
}

TEST_F(JsonSnapshotStoreTest, DedupeUnchangedStateReusesExistingId) {
    auto s = store();
    const auto payload = payloadWith("SAME");
    auto id1 = s.put(payload, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d1"}, 100);
    auto id2 = s.put(payload, SnapshotTrigger::Auto, {"LoadModule", "snd"}, 200);
    ASSERT_TRUE(id1 && id2);
    EXPECT_EQ(*id1, *id2);
    EXPECT_EQ(countFilesContaining(".json"), 1);  // one file for one state
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 1u);
    EXPECT_EQ((*list)[0].createdAtUtc, 100);  // original metadata retained
}

TEST_F(JsonSnapshotStoreTest, PruneKeepsLast20AutoSnapshots) {
    auto s = store();
    std::vector<std::string> ids;
    for (int i = 0; i < 21; ++i) {
        auto id = s.put(payloadWith("auto-" + std::to_string(i)), SnapshotTrigger::Auto,
                        {"SetDeviceEnabled", "d"}, 1000 + i);
        ASSERT_TRUE(id.has_value());
        ids.push_back(*id);
    }
    EXPECT_FALSE(fs::exists(dir_ / (ids.front() + ".json")));  // oldest pruned
    EXPECT_TRUE(fs::exists(dir_ / (ids[1] + ".json")));
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    EXPECT_EQ(list->size(), devmgr::daemon::kKeepAutoSnapshots);
    EXPECT_EQ((*list)[0].id, ids.back());
    // Oldest survivor keeps its now-dangling parent id; list tolerates it.
    EXPECT_EQ((*list)[19].id, ids[1]);
    EXPECT_EQ((*list)[19].parent, ids.front());
}

TEST_F(JsonSnapshotStoreTest, ManualSnapshotsSurvivePruning) {
    auto s = store();
    auto manual = s.put(payloadWith("keep-me"), SnapshotTrigger::Manual, {"", "precious"}, 10);
    ASSERT_TRUE(manual.has_value());
    for (int i = 0; i < 21; ++i) {
        ASSERT_TRUE(s.put(payloadWith("auto-" + std::to_string(i)), SnapshotTrigger::Auto,
                          {"SetDeviceEnabled", "d"}, 1000 + i)
                        .has_value());
    }
    EXPECT_TRUE(fs::exists(dir_ / (*manual + ".json")));
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    EXPECT_EQ(list->size(), devmgr::daemon::kKeepAutoSnapshots + 1);  // 20 autos + the manual
    auto snap = s.read(*manual);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->meta.trigger, SnapshotTrigger::Manual);
}

TEST_F(JsonSnapshotStoreTest, DeleteLastSnapshotEmptiesHead) {
    auto s = store();
    auto id = s.put(payloadWith("A"), SnapshotTrigger::Manual, {"", "only"}, 100);
    ASSERT_TRUE(id.has_value());
    ASSERT_TRUE(s.remove(*id).has_value());
    auto head = s.head();
    ASSERT_TRUE(head.has_value());
    EXPECT_FALSE(head->has_value());
    auto removedTwice = s.remove(*id);
    ASSERT_FALSE(removedTwice.has_value());
    EXPECT_EQ(removedTwice.error().code, Error::Code::NotFound);
}

TEST_F(JsonSnapshotStoreTest, DedupeTargetMissingIsRewrittenAndNotSelfParented) {
    auto s = store();
    const auto p1 = payloadWith("FIRST");
    const auto p2 = payloadWith("SECOND");
    auto id1 = s.put(p1, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d1"}, 100);
    auto id2 = s.put(p2, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d2"}, 200);
    ASSERT_TRUE(id1 && id2);
    ASSERT_TRUE(fs::remove(dir_ / (*id2 + ".json")));

    // Findings A + B15: missing HEAD target is rewritten, readable, listed once, and never
    // self-parented.
    auto repaired = s.put(p2, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d2"}, 300);
    ASSERT_TRUE(repaired.has_value()) << repaired.error().message;
    EXPECT_EQ(*repaired, *id2);
    auto snap = s.read(*id2);
    ASSERT_TRUE(snap.has_value()) << snap.error().message;
    EXPECT_NE(snap->meta.parent, *id2);
    EXPECT_FALSE(snap->meta.parent.has_value());
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    EXPECT_EQ(list->size(), 2u);
}

TEST_F(JsonSnapshotStoreTest, DedupeTargetCorruptIsQuarantinedRewrittenAndListedOnce) {
    auto s = store();
    const auto p1 = payloadWith("FIRST");
    const auto p2 = payloadWith("SECOND");
    auto id1 = s.put(p1, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d1"}, 100);
    auto id2 = s.put(p2, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d2"}, 200);
    ASSERT_TRUE(id1 && id2);

    const std::string name = *id2 + ".json";
    auto contents = fileContents(name);
    const auto pos = contents.find("SECOND");
    ASSERT_NE(pos, std::string::npos);
    contents.replace(pos, 6, "CORRUP");
    std::ofstream(dir_ / name, std::ios::trunc) << contents;

    // Findings A2 + B14 + B15: corrupt HEAD target is quarantined and rewritten; healthy hides
    // .bad-*.
    auto repaired = s.put(p2, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d2"}, 300);
    ASSERT_TRUE(repaired.has_value()) << repaired.error().message;
    EXPECT_EQ(*repaired, *id2);
    EXPECT_EQ(countFilesContaining(".bad-"), 1);

    auto snap = s.read(*id2);
    ASSERT_TRUE(snap.has_value()) << snap.error().message;
    EXPECT_NE(snap->meta.parent, *id2);
    EXPECT_EQ(snap->meta.parent, *id1);
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 2u);
    EXPECT_EQ((*list)[0].id, *id2);
    EXPECT_EQ((*list)[0].health, SnapshotHealth::Ok);
}

TEST_F(JsonSnapshotStoreTest, MultipleBadFilesForOneIdProduceOneCorruptRow) {
    auto s = store();
    const std::string id(64, 'a');
    std::ofstream(dir_ / (id + ".json.bad-100")) << "{bad1";
    std::ofstream(dir_ / (id + ".json.bad-200")) << "{bad2";
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 1u);
    EXPECT_EQ((*list)[0].id, id);
    EXPECT_EQ((*list)[0].health, SnapshotHealth::Corrupt);
}

TEST_F(JsonSnapshotStoreTest, FormatVersionTableCheckedWithoutNarrowing) {
    auto s = store();
    auto writeRaw = [&](const std::string& id, const std::string& versionExpr) {
        std::ofstream(dir_ / (id + ".json"))
            << R"({"formatVersion": )" << versionExpr << R"(, "id": ")" << id
            << R"(", "parent": null, "createdAtUtc": 42, "trigger": "auto",)"
            << R"( "reason": {"verb": "v", "subject": "s"}, "payload": {"entries": [], "modprobe_files": {}}})";
    };

    // Future versions (including > INT32_MAX and > INT64_MAX) -> Unsupported, untouched.
    const std::vector<std::pair<std::string, std::string>> futureCases = {
        {std::string(64, '1'), "2"},
        {std::string(64, '2'), "4294967297"},
        {std::string(64, '3'), "18446744073709551615"},
    };
    for (const auto& [id, ver] : futureCases) {
        writeRaw(id, ver);
        auto r = s.read(id);
        ASSERT_FALSE(r.has_value()) << ver;
        EXPECT_EQ(r.error().code, Error::Code::Unsupported) << ver;
        EXPECT_TRUE(fs::exists(dir_ / (id + ".json"))) << ver;
    }
    EXPECT_EQ(countFilesContaining(".bad-"), 0);

    // Invalid versions -> corrupt and quarantined.
    const std::vector<std::pair<std::string, std::string>> invalidCases = {
        {std::string(64, '4'), "0"},
        {std::string(64, '5'), "-1"},
        {std::string(64, '6'), "1.5"},
        {std::string(64, '7'), R"("1")"},
    };
    for (const auto& [id, ver] : invalidCases) {
        writeRaw(id, ver);
        auto r = s.read(id);
        ASSERT_FALSE(r.has_value()) << ver;
        EXPECT_EQ(r.error().code, Error::Code::Io) << ver;
        EXPECT_FALSE(fs::exists(dir_ / (id + ".json"))) << ver;
    }
    EXPECT_EQ(countFilesContaining(".bad-"), 4);
}

TEST_F(JsonSnapshotStoreTest, OversizedPayloadRefusedBeforeWriteAndOversizedFileListedUnsupported) {
    auto s = store();
    SnapshotPayload huge;
    huge.modprobeFiles["devmgr-big.conf"] =
        std::string(devmgr::daemon::validation::kJsonMaxBytes + 1U, 'x');
    auto putRes = s.put(huge, SnapshotTrigger::Manual, {"", "too-big"}, 100);
    ASSERT_FALSE(putRes.has_value());
    EXPECT_EQ(putRes.error().code, Error::Code::Io);
    EXPECT_NE(putRes.error().message.find("limit"), std::string::npos);
    EXPECT_EQ(countFilesContaining(".json"), 0);
    EXPECT_FALSE(fs::exists(dir_ / "HEAD"));

    // Existing oversized file on disk -> Unsupported in list, Io on read, untouched.
    const std::string id(64, 'b');
    {
        std::ofstream out(dir_ / (id + ".json"));
        out << std::string(devmgr::daemon::validation::kJsonMaxBytes + 1U, ' ');
    }
    auto readRes = s.read(id);
    ASSERT_FALSE(readRes.has_value());
    EXPECT_EQ(readRes.error().code, Error::Code::Io);
    EXPECT_TRUE(fs::exists(dir_ / (id + ".json")));
    EXPECT_EQ(countFilesContaining(".bad-"), 0);
    auto list = s.list();
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->size(), 1u);
    EXPECT_EQ((*list)[0].id, id);
    EXPECT_EQ((*list)[0].health, SnapshotHealth::Unsupported);
}

TEST_F(JsonSnapshotStoreTest, UnreadableSnapshotLeftUntouchedAndListedUnsupported) {
    auto s = store();
    // Directory in place of <id>.json
    const std::string dirId(64, 'c');
    fs::create_directories(dir_ / (dirId + ".json"));
    auto dirRead = s.read(dirId);
    ASSERT_FALSE(dirRead.has_value());
    EXPECT_EQ(dirRead.error().code, Error::Code::Io);
    EXPECT_TRUE(fs::is_directory(dir_ / (dirId + ".json")));
    EXPECT_EQ(countFilesContaining(".bad-"), 0);

    // Mode 000 snapshot under runWithoutDac -> listed Unsupported, read fails Io, no .bad-*.
    auto okId = s.put(payloadWith("PERM"), SnapshotTrigger::Manual, {"", "perm"}, 100);
    ASSERT_TRUE(okId.has_value());
    const fs::path target = dir_ / (*okId + ".json");
    ASSERT_EQ(::chmod(target.c_str(), 0000), 0);

    const int rc = devmgr::test::runWithoutDac([this, &okId]() -> int {
        auto ds = store();
        auto r = ds.read(*okId);
        if (r.has_value() || r.error().code != Error::Code::Io) return 2;
        auto listed = ds.list();
        if (!listed.has_value() || listed->size() != 2u) return 3;
        bool sawOkAsUnsupported = false;
        for (const auto& m : *listed) {
            if (m.id == *okId && m.health == SnapshotHealth::Unsupported) sawOkAsUnsupported = true;
        }
        return sawOkAsUnsupported ? 0 : 4;
    });
    EXPECT_EQ(rc, 0);
    EXPECT_TRUE(fs::exists(target));
    EXPECT_EQ(countFilesContaining(".bad-"), 0);
}

TEST_F(JsonSnapshotStoreTest, ListFailsWhenStoreDirIsAFile) {
    const fs::path fileDir = dir_ / "not-a-dir";
    std::ofstream(fileDir) << "nope";
    JsonSnapshotStore bad(fileDir.string());
    auto listed = bad.list();
    ASSERT_FALSE(listed.has_value());
    EXPECT_EQ(listed.error().code, Error::Code::Io);
}

TEST_F(JsonSnapshotStoreTest, GarbageHeadIgnoredWithoutQuarantineAndUnreadableHeadFailsPut) {
    auto s = store();
    std::ofstream(dir_ / "HEAD") << "not-a-valid-snapshot-id\n";
    auto id = s.put(payloadWith("H1"), SnapshotTrigger::Auto, {"v", "s"}, 100);
    ASSERT_TRUE(id.has_value()) << id.error().message;
    EXPECT_EQ(countFilesContaining("HEAD.bad-"), 0);
    auto snap = s.read(*id);
    ASSERT_TRUE(snap.has_value());
    EXPECT_FALSE(snap->meta.parent.has_value());

    // HEAD occupied by a directory -> put fails Io and writes nothing.
    fs::remove(dir_ / "HEAD");
    fs::create_directories(dir_ / "HEAD");
    auto blocked = s.put(payloadWith("H2"), SnapshotTrigger::Auto, {"v", "s2"}, 200);
    ASSERT_FALSE(blocked.has_value());
    EXPECT_EQ(blocked.error().code, Error::Code::Io);
    EXPECT_EQ(countFilesContaining(".json"), 1);
}

TEST_F(JsonSnapshotStoreTest, ManualSnapshotPromotesMatchingAutoAndKeepsFirstManualLabel) {
    auto s = store();
    const auto p = payloadWith("PROMOTE");
    auto autoId = s.put(p, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d1"}, 100);
    ASSERT_TRUE(autoId.has_value());

    auto manualId = s.put(p, SnapshotTrigger::Manual, {"", "before kernel upgrade"}, 200);
    ASSERT_TRUE(manualId.has_value());
    EXPECT_EQ(*manualId, *autoId);

    auto snap = s.read(*manualId);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->meta.trigger, SnapshotTrigger::Manual);
    EXPECT_EQ(snap->meta.reason.verb, "");
    EXPECT_EQ(snap->meta.reason.subject, "before kernel upgrade");
    EXPECT_EQ(snap->meta.createdAtUtc, 100);

    // Second manual request keeps the first label.
    auto manual2 = s.put(p, SnapshotTrigger::Manual, {"", "second label"}, 300);
    ASSERT_TRUE(manual2.has_value());
    auto snap2 = s.read(*manualId);
    ASSERT_TRUE(snap2.has_value());
    EXPECT_EQ(snap2->meta.reason.subject, "before kernel upgrade");

    // 21 later autos must not prune the promoted manual snapshot.
    for (int i = 0; i < 21; ++i) {
        ASSERT_TRUE(s.put(payloadWith("later-" + std::to_string(i)), SnapshotTrigger::Auto,
                          {"v", "s"}, 400 + i)
                        .has_value());
    }
    EXPECT_TRUE(fs::exists(dir_ / (*manualId + ".json")));
}

TEST_F(JsonSnapshotStoreTest, QuarantineFailureBlocksOverwriteOnPut) {
    auto s = store();
    const auto p = payloadWith("M6");
    auto id = s.put(p, SnapshotTrigger::Auto, {"v", "s"}, 100);
    ASSERT_TRUE(id.has_value());
    const std::string name = *id + ".json";
    auto contents = fileContents(name);
    const auto pos = contents.find("M6");
    ASSERT_NE(pos, std::string::npos);
    contents.replace(pos, 2, "NO");
    std::ofstream(dir_ / name, std::ios::trunc) << contents;

    ASSERT_EQ(::chmod(dir_.c_str(), 0555), 0);
    const int rc = devmgr::test::runWithoutDac([this, &p, &name]() -> int {
        auto ds = store();
        auto r = ds.put(p, SnapshotTrigger::Auto, {"v", "s2"}, 200);
        if (r.has_value()) return 2;
        if (r.error().code != Error::Code::Io) return 3;
        // File must not be rewritten if quarantine failed.
        if (fileContents(name).find("NO") == std::string::npos) return 4;
        return 0;
    });
    ASSERT_EQ(::chmod(dir_.c_str(), 0755), 0);
    EXPECT_EQ(rc, 0);
}

TEST_F(JsonSnapshotStoreTest, DedupeHealthyExistingFileReturnsIdAndPreservesContent) {
    auto s = store();
    const auto p1 = payloadWith("KEEP");
    const auto p2 = payloadWith("OTHER");
    auto id1 = s.put(p1, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d1"}, 100);
    auto id2 = s.put(p2, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d2"}, 200);
    ASSERT_TRUE(id1 && id2);
    const std::string before = fileContents(*id1 + ".json");

    auto reused = s.put(p1, SnapshotTrigger::Auto, {"SetDeviceEnabled", "d3"}, 300);
    ASSERT_TRUE(reused.has_value());
    EXPECT_EQ(*reused, *id1);
    EXPECT_EQ(fileContents(*id1 + ".json"), before);
}

TEST_F(JsonSnapshotStoreTest, ProtectedIdSurvivesPruningAtTwentyOneAutos) {
    auto s = store();
    std::vector<std::string> ids;
    for (int i = 0; i < 20; ++i) {
        auto id = s.put(payloadWith("p-" + std::to_string(i)), SnapshotTrigger::Auto,
                        {"SetDeviceEnabled", "d"}, 1000 + i);
        ASSERT_TRUE(id.has_value());
        ids.push_back(*id);
    }
    const std::string oldest = ids.front();
    auto twentyFirst = s.put(payloadWith("p-20"), SnapshotTrigger::Auto,
                             {"SnapshotRestore", oldest}, 2000, {oldest});
    ASSERT_TRUE(twentyFirst.has_value());
    EXPECT_TRUE(fs::exists(dir_ / (oldest + ".json")));

    // A 22nd auto still keeps the protected oldest while pruning the oldest unprotected auto.
    auto twentySecond = s.put(payloadWith("p-21"), SnapshotTrigger::Auto,
                              {"SnapshotRestore", oldest}, 2001, {oldest});
    ASSERT_TRUE(twentySecond.has_value());
    EXPECT_TRUE(fs::exists(dir_ / (oldest + ".json")));
    EXPECT_FALSE(fs::exists(dir_ / (ids[1] + ".json")));
}

// Finding M1: an off-chain SnapshotRestore safety snapshot created recently
// must survive pruning after HEAD moves back onto an older chain and another
// auto snapshot is written; the oldest on-chain auto is pruned instead.
TEST_F(JsonSnapshotStoreTest, OffChainSafetySnapshotSurvivesPruningAfterLaterVerbs) {
    auto s = store();
    std::vector<std::string> chainIds;
    for (int i = 1; i <= 19; ++i) {
        auto id = s.put(payloadWith("A-" + std::to_string(i)), SnapshotTrigger::Auto,
                        {"SetDeviceEnabled", "d"}, 1000 + i);
        ASSERT_TRUE(id.has_value());
        chainIds.push_back(*id);
    }

    // Restoring A19 takes safety snapshot X at t=2000.
    auto safetyX = s.put(payloadWith("X-safety"), SnapshotTrigger::Auto,
                         {"SnapshotRestore", chainIds.back()}, 2000, {chainIds.back()});
    ASSERT_TRUE(safetyX.has_value());

    // Next verb's pre-mutation capture matches A19, moving HEAD back to A19
    // (making safetyX off-chain).
    auto backToA19 =
        s.put(payloadWith("A-19"), SnapshotTrigger::Auto, {"SetDeviceEnabled", "d"}, 2001);
    ASSERT_TRUE(backToA19.has_value());
    EXPECT_EQ(*backToA19, chainIds.back());

    // Subsequent verb writes Y at t=2002: chain Y -> A19 -> ... -> A1 has 20
    // entries, plus off-chain safetyX = 21 autos total. A1 (t=1001) must be
    // pruned while safetyX (t=2000) survives.
    auto snapY =
        s.put(payloadWith("Y-new"), SnapshotTrigger::Auto, {"SetDeviceEnabled", "d"}, 2002);
    ASSERT_TRUE(snapY.has_value());

    EXPECT_TRUE(fs::exists(dir_ / (*safetyX + ".json")));
    EXPECT_TRUE(s.read(*safetyX).has_value());
    EXPECT_FALSE(fs::exists(dir_ / (chainIds.front() + ".json")));
}

TEST_F(JsonSnapshotStoreTest, CleanupStaleTempFilesRemovesOnlySnapshotTmpFiles) {
    auto s = store();
    auto id = s.put(payloadWith("A"), SnapshotTrigger::Auto, {"v", "s"}, 100);
    ASSERT_TRUE(id.has_value());

    std::ofstream(dir_ / "HEAD.tmp") << "partial";
    std::ofstream(dir_ / "deadbeef.json.tmp") << "{partial";
    std::ofstream(dir_ / "unrelated.tmp") << "keep";
    fs::create_directories(dir_ / "dir.json.tmp");

    const auto removed = s.cleanupStaleTempFiles();
    ASSERT_EQ(removed.size(), 2u);
    EXPECT_EQ(removed[0], "HEAD.tmp");
    EXPECT_EQ(removed[1], "deadbeef.json.tmp");
    EXPECT_FALSE(fs::exists(dir_ / "HEAD.tmp"));
    EXPECT_FALSE(fs::exists(dir_ / "deadbeef.json.tmp"));
    EXPECT_TRUE(fs::exists(dir_ / "unrelated.tmp"));
    EXPECT_TRUE(fs::is_directory(dir_ / "dir.json.tmp"));
    EXPECT_TRUE(s.read(*id).has_value());
}
