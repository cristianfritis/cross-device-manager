#include <ctime>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/src/cli.hpp"
#include "devmgr/core/device_detail_fields.hpp"
#include "devmgr/core/models.hpp"
#include "devmgr/core/result.hpp"
#include "devmgr/core/snapshot_diff.hpp"
#include "devmgr/core/snapshot_models.hpp"

using devmgr::core::Error;
using devmgr::core::RestoreOutcome;
using devmgr::core::SnapshotMeta;
using devmgr::core::SnapshotTrigger;
namespace cli = devmgr::cli;

namespace {

// 64-char hex-ish id from a prefix, padded so the display/short-id paths see a
// realistic shape while tests keep full control of the prefix.
std::string id64(std::string prefix, char fill = '0') {
    prefix.resize(64, fill);
    return prefix;
}

SnapshotMeta meta(std::string id, SnapshotTrigger trigger, std::string verb, std::string subject) {
    SnapshotMeta m;
    m.id = std::move(id);
    m.trigger = trigger;
    m.reason.verb = std::move(verb);
    m.reason.subject = std::move(subject);
    m.createdAtUtc = 1700000000;
    return m;
}

// In-memory IPrivilegedChannel: serves a fixed snapshot list, records the
// mutating calls, and can be told to fail any verb with a chosen Error. Only
// the snapshot verbs are exercised; the Phase 4 device/module verbs are unused
// stubs.
class FakeChannel final : public devmgr::pal::IPrivilegedChannel {
   public:
    std::vector<SnapshotMeta> list;
    std::optional<Error> listError;
    std::optional<Error> createError;
    std::optional<Error> restoreError;
    std::optional<Error> deleteError;
    std::optional<Error> diffError;

    std::optional<std::string> createdLabel;
    std::optional<std::string> restoredId;
    std::optional<std::string> deletedId;
    RestoreOutcome outcome;
    std::optional<std::string> diffedBase;
    std::optional<std::string> diffedTarget;
    devmgr::core::SnapshotDiff diff;
    std::string createdId = id64("cafe");

    devmgr::core::Result<std::vector<SnapshotMeta>> snapshotList() override {
        if (listError) return tl::unexpected(*listError);
        return list;
    }
    devmgr::core::Result<std::string> snapshotCreate(const std::string& label) override {
        createdLabel = label;
        if (createError) return tl::unexpected(*createError);
        return createdId;
    }
    devmgr::core::Result<RestoreOutcome> snapshotRestore(const std::string& id) override {
        restoredId = id;
        if (restoreError) return tl::unexpected(*restoreError);
        outcome.snapshotId = id;
        return outcome;
    }
    devmgr::core::Result<void> snapshotDelete(const std::string& id) override {
        deletedId = id;
        if (deleteError) return tl::unexpected(*deleteError);
        return {};
    }
    devmgr::core::Result<devmgr::core::SnapshotDiff> snapshotDiff(
        const std::string& baseId, const std::string& targetId) override {
        diffedBase = baseId;
        diffedTarget = targetId;
        if (diffError) return tl::unexpected(*diffError);
        return diff;
    }

    // Unused Phase 4 verbs.
    devmgr::core::Result<void> setDeviceEnabled(const devmgr::core::Device&, bool) override {
        return {};
    }
    devmgr::core::Result<void> loadModule(const std::string&) override { return {}; }
    devmgr::core::Result<void> unloadModule(const std::string&) override { return {}; }
    devmgr::core::Result<void> bindDriver(const devmgr::core::Device&,
                                          const std::string&) override {
        return {};
    }
    devmgr::core::Result<void> unbindDriver(const devmgr::core::Device&) override { return {}; }
    devmgr::core::Result<std::vector<devmgr::core::DisabledDeviceEntry>> listDisabledDevices()
        override {
        return std::vector<devmgr::core::DisabledDeviceEntry>{};
    }
    devmgr::core::Result<devmgr::core::KernelLogReply> readDeviceLogs(
        const std::string& path, const devmgr::core::KernelLogQuery& query,
        bool interactive) override {
        logPaths.push_back(path);
        logQueries.push_back(query);
        logInteractiveFlags.push_back(interactive);
        if (logError) return tl::unexpected(*logError);
        return logReply;
    }
    std::optional<Error> logError;
    devmgr::core::KernelLogReply logReply;
    std::vector<std::string> logPaths;
    std::vector<devmgr::core::KernelLogQuery> logQueries;
    std::vector<bool> logInteractiveFlags;
};

// Convenience: run the CLI and capture streams + exit code.
struct Run {
    int code;
    std::string out;
    std::string err;
};
Run invoke(FakeChannel& ch, const std::vector<std::string>& args) {
    std::ostringstream out;
    std::ostringstream err;
    const int code = cli::run(ch, args, out, err);
    return {code, out.str(), err.str()};
}

}  // namespace

TEST(CliUsage, NoArgsIsUsageError) {
    FakeChannel ch;
    auto r = invoke(ch, {});
    EXPECT_EQ(r.code, cli::kUsage);
    EXPECT_NE(r.err.find("usage: devmgr"), std::string::npos);
}

TEST(CliUsage, NonSnapshotGroupIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"widgets", "list"}).code, cli::kUsage);
}

TEST(CliUsage, UnknownSnapshotVerbIsUsageError) {
    FakeChannel ch;
    auto r = invoke(ch, {"snapshot", "frobnicate"});
    EXPECT_EQ(r.code, cli::kUsage);
    EXPECT_NE(r.err.find("unknown snapshot command 'frobnicate'"), std::string::npos);
}

TEST(CliList, EmptyPrintsPlaceholder) {
    FakeChannel ch;
    auto r = invoke(ch, {"snapshot", "list"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_EQ(r.out, "(no snapshots)\n");
}

TEST(CliList, RowsShowShortIdTriggerAndReason) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("aa11"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.list.push_back(meta(id64("bb22"), SnapshotTrigger::Manual, "", "before-experiment"));
    auto r = invoke(ch, {"snapshot", "list"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_NE(r.out.find(id64("aa11").substr(0, 12)), std::string::npos);
    EXPECT_NE(r.out.find("auto"), std::string::npos);
    EXPECT_NE(r.out.find("SetDeviceEnabled /sys/x"), std::string::npos);
    EXPECT_NE(r.out.find("manual"), std::string::npos);
    EXPECT_NE(r.out.find("before-experiment"), std::string::npos);
}

TEST(CliList, CorruptSnapshotIsMarked) {
    FakeChannel ch;
    auto m = meta(id64("dd44"), SnapshotTrigger::Auto, "LoadModule", "evil");
    m.health = devmgr::core::SnapshotHealth::Corrupt;
    ch.list.push_back(m);
    auto r = invoke(ch, {"snapshot", "list"});
    EXPECT_NE(r.out.find("(corrupt)"), std::string::npos);
}

TEST(CliList, JsonEmitsRawMetadata) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("aa11"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "list", "--json"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_NE(r.out.find(id64("aa11")), std::string::npos);  // full id, not the short form
    EXPECT_NE(r.out.find("\"trigger\":\"auto\""), std::string::npos);
}

TEST(CliList, UnknownArgumentIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"snapshot", "list", "--wat"}).code, cli::kUsage);
}

TEST(CliCreate, NoLabelSendsEmptyLabelAndPrintsId) {
    FakeChannel ch;
    auto r = invoke(ch, {"snapshot", "create"});
    EXPECT_EQ(r.code, cli::kOk);
    ASSERT_TRUE(ch.createdLabel.has_value());
    EXPECT_EQ(*ch.createdLabel, "");  // TUI parity: unlabeled manual snapshot allowed
    EXPECT_EQ(r.out, ch.createdId + "\n");
}

TEST(CliCreate, LabelIsForwarded) {
    FakeChannel ch;
    auto r = invoke(ch, {"snapshot", "create", "--label", "pre-flash"});
    EXPECT_EQ(r.code, cli::kOk);
    ASSERT_TRUE(ch.createdLabel.has_value());
    EXPECT_EQ(*ch.createdLabel, "pre-flash");
}

TEST(CliCreate, LabelWithoutValueIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"snapshot", "create", "--label"}).code, cli::kUsage);
}

TEST(CliCreate, PermissionDeniedMapsToExitThree) {
    FakeChannel ch;
    ch.createError = Error{Error::Code::Permission, "not authorized"};
    auto r = invoke(ch, {"snapshot", "create"});
    EXPECT_EQ(r.code, cli::kNotAuthorized);
    EXPECT_EQ(r.err, "devmgr: not authorized\n");  // one line, no trace
}

TEST(CliRestore, UniquePrefixResolvesToFullIdAndPrintsOutcome) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.list.push_back(meta(id64("beef1"), SnapshotTrigger::Manual, "", "keep"));
    ch.outcome.safetySnapshotId = id64("5afe");
    ch.outcome.items.push_back(
        {.subject = "/sys/x", .action = "re-enable", .status = "ok", .detail = ""});
    auto r = invoke(ch, {"snapshot", "restore", "dead"});  // unique prefix
    EXPECT_EQ(r.code, cli::kOk);
    ASSERT_TRUE(ch.restoredId.has_value());
    EXPECT_EQ(*ch.restoredId, id64("dead0"));  // resolved to the full id
    EXPECT_NE(r.out.find("restored " + id64("dead0").substr(0, 12)), std::string::npos);
    EXPECT_NE(r.out.find("ok  re-enable  /sys/x"), std::string::npos);
}

TEST(CliRestore, AmbiguousPrefixListsMatchesAndChangesNothing) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.list.push_back(meta(id64("dead1"), SnapshotTrigger::Manual, "", "keep"));
    auto r = invoke(ch, {"snapshot", "restore", "dead"});  // matches both
    EXPECT_EQ(r.code, cli::kNotFound);
    EXPECT_NE(r.err.find("ambiguous"), std::string::npos);
    EXPECT_NE(r.err.find(id64("dead0")), std::string::npos);
    EXPECT_NE(r.err.find(id64("dead1")), std::string::npos);
    EXPECT_FALSE(ch.restoredId.has_value());  // no mutation on ambiguity
}

TEST(CliRestore, NoMatchIsNotFoundAndChangesNothing) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "restore", "ffff"});
    EXPECT_EQ(r.code, cli::kNotFound);
    EXPECT_NE(r.err.find("no snapshot matches id 'ffff'"), std::string::npos);
    EXPECT_FALSE(ch.restoredId.has_value());
}

TEST(CliRestore, MissingIdIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"snapshot", "restore"}).code, cli::kUsage);
}

TEST(CliRestore, GuardRefusedItemStillSucceeds) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.outcome.safetySnapshotId = id64("5afe");
    ch.outcome.items.push_back({.subject = "/sys/x",
                                .action = "re-apply-disable",
                                .status = "guard-refused",
                                .detail = "backs the root filesystem"});
    auto r = invoke(ch, {"snapshot", "restore", "dead0"});
    EXPECT_EQ(r.code, cli::kOk);  // partial convergence is success, reported per item
    EXPECT_NE(r.out.find("guard-refused  re-apply-disable  /sys/x — backs the root filesystem"),
              std::string::npos);
}

TEST(CliRestore, DaemonNotFoundMapsToExitTwo) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.restoreError = Error{Error::Code::NotFound, "no such snapshot"};
    auto r = invoke(ch, {"snapshot", "restore", "dead0"});
    EXPECT_EQ(r.code, cli::kNotFound);
}

TEST(CliDelete, UniquePrefixResolvesAndConfirms) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "delete", "dead0"});
    EXPECT_EQ(r.code, cli::kOk);
    ASSERT_TRUE(ch.deletedId.has_value());
    EXPECT_EQ(*ch.deletedId, id64("dead0"));
    EXPECT_EQ(r.out, "deleted " + id64("dead0").substr(0, 12) + "\n");
}

TEST(CliDelete, AmbiguousPrefixChangesNothing) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.list.push_back(meta(id64("dead1"), SnapshotTrigger::Manual, "", "keep"));
    auto r = invoke(ch, {"snapshot", "delete", "dead"});
    EXPECT_EQ(r.code, cli::kNotFound);
    EXPECT_FALSE(ch.deletedId.has_value());
}

TEST(CliErrors, DaemonUnreachableMapsToExitFour) {
    FakeChannel ch;
    // The exact text coreErrorFor() emits for a bus with no devmgrd.
    ch.listError = Error{Error::Code::Io, "helper devmgrd is not available"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kUnreachable);
    // Every verb lists (or calls) first, so all surface exit 4 when down.
    EXPECT_EQ(invoke(ch, {"snapshot", "restore", "dead0"}).code, cli::kUnreachable);
}

TEST(CliErrors, TimeoutMapsToExitFour) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Busy, "helper timed out"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kUnreachable);
}

TEST(CliErrors, GenericIoFailureMapsToExitFive) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Io, "snapshots dir is not writable"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kFailed);
}

// Daemon-unavailability arriving as an Io error message (a systemd/D-Bus name
// embedded in the text, or an activation/connection failure) must classify as
// unreachable (exit 4), not a reached-but-failed op (exit 5) — Scenario 8's
// masked-daemon case is the "Unit ... is masked." row below. Matching is a
// case-insensitive substring, so wording/capitalization drift is tolerated.
class CliUnreachableMessages : public testing::TestWithParam<std::string> {};

TEST_P(CliUnreachableMessages, MapToExitFour) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Io, GetParam()};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kUnreachable) << GetParam();
}

INSTANTIATE_TEST_SUITE_P(
    DaemonDown, CliUnreachableMessages,
    testing::Values(
        // The marker coreErrorFor() emits for a bus with no devmgrd.
        std::string{"helper devmgrd is not available"},
        // systemd refused activation because the unit is masked (Scenario 8).
        std::string{"Unit devmgrd.service is masked."},
        // Same, but with the stable systemd error name prefixed to the message.
        std::string{"org.freedesktop.systemd1.UnitMasked: Unit devmgrd.service is masked."},
        // D-Bus has no .service file / no owner for the bus name.
        std::string{"The name org.devmgr.Manager1 was not provided by any .service files"},
        // The system bus socket itself is absent (daemon and bus both down).
        std::string{"Failed to connect to socket /run/dbus/system_bus_socket: No such file or "
                    "directory"},
        // Case-insensitivity: an upper-cased phrase still classifies as down.
        std::string{"UNIT DEVMGRD.SERVICE IS MASKED."}));

// The counterpart: Io failures from a reached daemon (or an unrelated local I/O
// error) stay exit 5. "No such file or directory" in isolation — not about the
// bus socket — must NOT be mistaken for an unreachable bus.
class CliFailedMessages : public testing::TestWithParam<std::string> {};

TEST_P(CliFailedMessages, MapToExitFive) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Io, GetParam()};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kFailed) << GetParam();
}

INSTANTIATE_TEST_SUITE_P(
    ReachedButFailed, CliFailedMessages,
    testing::Values(std::string{"random I/O failure"}, std::string{"snapshots dir is not writable"},
                    std::string{"snapshot dead0 is corrupt"},
                    std::string{"restore item failed: No such file or directory"}));

INSTANTIATE_TEST_SUITE_P(
    StoreIntegrityRefusals, CliFailedMessages,
    testing::Values(
        std::string{"could not save state.json (open /var/lib/devmgrd/state.json.tmp: Is a "
                    "directory); device re-enabled"},
        std::string{"could not save state.json (open /var/lib/devmgrd/state.json.tmp: Is a "
                    "directory) and re-enabling failed (write failed: Input/output error); the "
                    "device is disabled and not recorded"},
        std::string{"device enabled, but state.json could not be updated (open "
                    "/var/lib/devmgrd/state.json.tmp: Is a directory); devmgr will disable it "
                    "again on the next hotplug or restart unless you retry the enable after "
                    "fixing the disk"},
        std::string{"device /sys/devices/usb1/1-4 has a serial (BAD\\xffSER) that is not valid "
                    "UTF-8; devmgr cannot record it"},
        std::string{"/etc/modprobe.d/devmgr-blacklist.conf is not valid UTF-8; save it as UTF-8 "
                    "and retry"},
        std::string{"read snapshot /var/lib/devmgrd/snapshots/dead.json: not a regular file"},
        std::string{"read snapshot /var/lib/devmgrd/snapshots/dead.json: Permission denied"},
        std::string{"read snapshot /var/lib/devmgrd/snapshots/dead.json is 1048577 bytes; limit "
                    "1048576"},
        std::string{"snapshot deadbeef written, but its durability is not confirmed (fsync "
                    "directory /var/lib/devmgrd/snapshots: Input/output error); mutation refused"},
        std::string{"restore of deadbeef applied (safety snapshot cafebabe), but state.json "
                    "durability is not confirmed (fsync directory /var/lib/devmgrd: Input/output "
                    "error)"},
        std::string{"device disabled and recorded, but state.json durability is not confirmed "
                    "(fsync directory /var/lib/devmgrd: Input/output error)"},
        std::string{"device enabled and its record removed, but state.json durability is not "
                    "confirmed (fsync directory /var/lib/devmgrd: Input/output error)"},
        std::string{"state.json could not be loaded (cannot load /var/lib/devmgrd/state.json: "
                    "invalid JSON); repair or restore the file and restart devmgrd"}));

// The remaining domain codes keep their own exit code, independent of message.
TEST(CliErrors, UnsupportedApiMapsToExitFive) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Unsupported, "devmgrd too old (API 2 < 3) — restart"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kFailed);
}

TEST(CliErrors, ConflictMapsToExitFive) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.restoreError = Error{Error::Code::Conflict, "critical device"};
    EXPECT_EQ(invoke(ch, {"snapshot", "restore", "dead0"}).code, cli::kFailed);
}

TEST(CliErrors, NetworkMapsToExitFive) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Network, "provider unreachable"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kFailed);
}

TEST(CliErrors, NotFoundMapsToExitTwo) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::NotFound, "no such snapshot"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kNotFound);
}

TEST(CliErrors, PermissionMapsToExitThree) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::Permission, "polkit denied"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kNotAuthorized);
}

TEST(CliErrors, InvalidArgsMapsToExitOne) {
    FakeChannel ch;
    ch.listError = Error{Error::Code::InvalidArgs, "label too long"};
    EXPECT_EQ(invoke(ch, {"snapshot", "list"}).code, cli::kUsage);
}

// ---- history ----

TEST(CliHistory, EmptyPrintsPlaceholder) {
    FakeChannel ch;
    auto r = invoke(ch, {"snapshot", "history"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_EQ(r.out, "(no snapshots)\n");
}

TEST(CliHistory, MarksHeadLastGoodAndChainStart) {
    FakeChannel ch;
    // Newest first: the child (HEAD) then its parent (a chain start).
    auto child = meta(id64("bb22"), SnapshotTrigger::Manual, "", "newest");
    child.parent = id64("aa11");
    ch.list.push_back(child);
    ch.list.push_back(meta(id64("aa11"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "history"});
    EXPECT_EQ(r.code, cli::kOk);
    // The child tip carries HEAD + last good; the parent, whose own parent is
    // absent from the list, is a chain start.
    EXPECT_NE(r.out.find(id64("bb22").substr(0, 12)), std::string::npos);
    EXPECT_NE(r.out.find("[HEAD, last good]"), std::string::npos);
    EXPECT_NE(r.out.find("[chain start]"), std::string::npos);
}

TEST(CliHistory, JsonEmitsRawMetadata) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("aa11"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "history", "--json"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_NE(r.out.find(id64("aa11")), std::string::npos);  // full id
    EXPECT_NE(r.out.find("\"trigger\":\"auto\""), std::string::npos);
}

TEST(CliHistory, UnknownArgumentIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"snapshot", "history", "--wat"}).code, cli::kUsage);
}

// ---- diff ----

devmgr::core::SnapshotDiffEntry deviceEntry() {
    return {.kind = devmgr::core::kDiffKindDevice,
            .key = "usb 1d6b:0002 @2-1",
            .before = devmgr::core::kDiffStateEnabled,
            .after = devmgr::core::kDiffStateAbsent};
}

TEST(CliDiff, TwoSnapshotsResolveBothAndPrintEntries) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.list.push_back(meta(id64("beef1"), SnapshotTrigger::Manual, "", "keep"));
    ch.diff.entries.push_back(deviceEntry());
    auto r = invoke(ch, {"snapshot", "diff", "dead", "beef"});
    EXPECT_EQ(r.code, cli::kOk);
    ASSERT_TRUE(ch.diffedBase.has_value());
    ASSERT_TRUE(ch.diffedTarget.has_value());
    EXPECT_EQ(*ch.diffedBase, id64("dead0"));    // resolved from prefix
    EXPECT_EQ(*ch.diffedTarget, id64("beef1"));  // resolved from prefix
    EXPECT_NE(r.out.find("usb 1d6b:0002 @2-1: enabled -> absent"), std::string::npos);
}

TEST(CliDiff, OneArgDiffsAgainstLiveState) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    // No entries ⇒ identical: the explicit no-differences line, not an empty result.
    auto r = invoke(ch, {"snapshot", "diff", "dead0"});
    EXPECT_EQ(r.code, cli::kOk);
    ASSERT_TRUE(ch.diffedTarget.has_value());
    EXPECT_EQ(*ch.diffedTarget, "");  // empty target ⇒ live state
    EXPECT_NE(r.out.find("No differences."), std::string::npos);
}

TEST(CliDiff, JsonEmitsDiffShape) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.diff.entries.push_back(deviceEntry());
    auto r = invoke(ch, {"snapshot", "diff", "dead0", "--json"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_NE(r.out.find("\"kind\":\"device\""), std::string::npos);
    EXPECT_NE(r.out.find("\"differences\":true"), std::string::npos);
}

TEST(CliDiff, NoArgsIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"snapshot", "diff"}).code, cli::kUsage);
}

TEST(CliDiff, UnknownPrefixIsNotFound) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "diff", "ffff"});
    EXPECT_EQ(r.code, cli::kNotFound);
    EXPECT_FALSE(ch.diffedBase.has_value());  // never reached the daemon
}

TEST(CliDiff, CorruptSnapshotMapsToExitFive) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.diffError = Error{Error::Code::Io, "snapshot dead0 is corrupt"};
    EXPECT_EQ(invoke(ch, {"snapshot", "diff", "dead0"}).code, cli::kFailed);
}

// ---- restore --preview ----

TEST(CliRestorePreview, PrintsChangeAndNoteWithoutRestoring) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    ch.diff.entries.push_back(deviceEntry());
    auto r = invoke(ch, {"snapshot", "restore", "--preview", "dead0"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_FALSE(ch.restoredId.has_value());   // nothing restored
    ASSERT_TRUE(ch.diffedTarget.has_value());  // previewed against live state
    EXPECT_EQ(*ch.diffedTarget, "");
    EXPECT_NE(r.out.find("Restore preview for " + id64("dead0").substr(0, 12)), std::string::npos);
    EXPECT_NE(r.out.find("Changes (current state -> after restore):"), std::string::npos);
    EXPECT_NE(r.out.find("Convergence may be partial"), std::string::npos);
}

TEST(CliRestorePreview, IdenticalSnapshotSaysNothingWouldChange) {
    FakeChannel ch;
    ch.list.push_back(meta(id64("dead0"), SnapshotTrigger::Auto, "SetDeviceEnabled", "/sys/x"));
    auto r = invoke(ch, {"snapshot", "restore", "--preview", "dead0"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_FALSE(ch.restoredId.has_value());
    EXPECT_NE(r.out.find("already matches the current state"), std::string::npos);
}

TEST(CliRestorePreview, MissingIdIsUsageError) {
    FakeChannel ch;
    EXPECT_EQ(invoke(ch, {"snapshot", "restore", "--preview"}).code, cli::kUsage);
}

// ---- Inventory verbs (design D6) -------------------------------------------

namespace {

// Counts calls so "this path made no connection attempt" is asserted against
// the seam rather than inferred from the absence of an error.
class CountingChannel final : public devmgr::pal::IPrivilegedChannel {
   public:
    int calls = 0;
    devmgr::core::Result<void> setDeviceEnabled(const devmgr::core::Device&, bool) override {
        ++calls;
        return {};
    }
    devmgr::core::Result<void> bindDriver(const devmgr::core::Device&,
                                          const std::string&) override {
        ++calls;
        return {};
    }
    devmgr::core::Result<void> unbindDriver(const devmgr::core::Device&) override {
        ++calls;
        return {};
    }
    devmgr::core::Result<void> loadModule(const std::string&) override {
        ++calls;
        return {};
    }
    devmgr::core::Result<void> unloadModule(const std::string&) override {
        ++calls;
        return {};
    }
    devmgr::core::Result<std::vector<devmgr::core::DisabledDeviceEntry>> listDisabledDevices()
        override {
        ++calls;
        return std::vector<devmgr::core::DisabledDeviceEntry>{};
    }
    devmgr::core::Result<std::vector<SnapshotMeta>> snapshotList() override {
        ++calls;
        return std::vector<SnapshotMeta>{};
    }
    devmgr::core::Result<std::string> snapshotCreate(const std::string&) override {
        ++calls;
        return std::string{};
    }
    devmgr::core::Result<devmgr::core::SnapshotDiff> snapshotDiff(const std::string&,
                                                                  const std::string&) override {
        ++calls;
        return devmgr::core::SnapshotDiff{};
    }
    devmgr::core::Result<RestoreOutcome> snapshotRestore(const std::string&) override {
        ++calls;
        return RestoreOutcome{};
    }
    devmgr::core::Result<void> snapshotDelete(const std::string&) override {
        ++calls;
        return {};
    }
    devmgr::core::Result<devmgr::core::KernelLogReply> readDeviceLogs(
        const std::string&, const devmgr::core::KernelLogQuery&, bool) override {
        ++calls;
        return devmgr::core::KernelLogReply{};
    }
};

// A scriptable enumerator: either a device list or a failure, so "the query
// failed" and "the query found nothing" can be told apart in a test the same
// way a caller must be able to tell them apart at the exit code.
class FakeEnumerator final : public devmgr::pal::IDeviceEnumerator {
   public:
    std::vector<devmgr::core::Device> devices;
    std::optional<Error> failure;
    int calls = 0;
    devmgr::core::Result<std::vector<devmgr::core::Device>> enumerate() override {
        ++calls;
        if (failure) return tl::unexpected(*failure);
        return devices;
    }
};

devmgr::core::Device mouse() {
    devmgr::core::Device d;
    d.id = devmgr::core::DeviceId{"dev-1"};
    d.bus = devmgr::core::BusType::Usb;
    d.name = "Wireless Receiver";
    d.status = devmgr::core::DeviceStatus::Active;
    d.nativeId = "/sys/devices/pci0000:00/usb1/1-2";
    d.hardwareId = "usb:v046DpC52B";
    d.vendorId = "046d";
    d.productId = "c52b";
    return d;
}

struct Inventory {
    CountingChannel channel;
    FakeEnumerator enumerator;
    bool enumerationImplemented = true;

    Run invoke(const std::vector<std::string>& args) {
        std::ostringstream out;
        std::ostringstream err;
        const cli::Context context{.channel = channel,
                                   .enumerator = enumerator,
                                   .capabilities = {.deviceEnumeration = enumerationImplemented}};
        const int code = cli::run(context, args, out, err);
        return {code, out.str(), err.str()};
    }
};

}  // namespace

// design D6: the inventory verbs reach no helper, so a dead daemon cannot stop
// a user from seeing what hardware is present.
TEST(CliDevices, ListReadsTheEnumeratorAndNeverTheChannel) {
    Inventory f;
    f.enumerator.devices = {mouse()};
    auto r = f.invoke({"devices", "list"});
    EXPECT_EQ(r.code, cli::kOk);
    EXPECT_EQ(f.channel.calls, 0);
    EXPECT_NE(r.out.find("Wireless Receiver"), std::string::npos) << r.out;
    EXPECT_NE(r.out.find("USB"), std::string::npos) << r.out;
}

// task 6.2: nothing before a verb that needs the channel may touch it.
TEST(CliDevices, UsagePathsMakeNoConnectionAttempt) {
    for (const std::vector<std::string>& args :
         {std::vector<std::string>{}, std::vector<std::string>{"nonsense"},
          std::vector<std::string>{"devices"}, std::vector<std::string>{"devices", "bogus"}}) {
        Inventory f;
        auto r = f.invoke(args);
        EXPECT_EQ(r.code, cli::kUsage);
        EXPECT_EQ(f.channel.calls, 0) << "reached the channel for a usage path";
    }
}

// task 6.6: enumeration failure is kFailed and is distinguishable from an
// empty device set. It must never print an empty list and report success.
TEST(CliDevices, EnumerationFailureIsDistinguishableFromZeroDevices) {
    Inventory failing;
    failing.enumerator.failure = Error{devmgr::core::Error::Code::Io, "udev enumerate failed"};
    auto bad = failing.invoke({"devices", "list"});
    EXPECT_EQ(bad.code, cli::kFailed);
    EXPECT_TRUE(bad.out.empty()) << bad.out;
    EXPECT_NE(bad.err.find("cannot read devices"), std::string::npos) << bad.err;

    Inventory empty;
    auto none = empty.invoke({"devices", "list"});
    EXPECT_EQ(none.code, cli::kOk);
    EXPECT_NE(none.out.find("(no devices)"), std::string::npos) << none.out;
}

// task 6.8: structured output parses, carries only device data, and repeats
// byte for byte over an unchanged device set.
TEST(CliDevices, JsonIsParseableDeviceDataAndDeterministic) {
    Inventory f;
    f.enumerator.devices = {mouse()};
    auto first = f.invoke({"devices", "list", "--json"});
    auto second = f.invoke({"devices", "list", "--json"});
    EXPECT_EQ(first.code, cli::kOk);
    EXPECT_EQ(first.out, second.out);  // byte-identical across runs

    const auto parsed = nlohmann::json::parse(first.out);
    ASSERT_TRUE(parsed.is_array());
    ASSERT_EQ(parsed.size(), 1U);
    EXPECT_EQ(parsed[0]["name"], "Wireless Receiver");
    EXPECT_EQ(parsed[0]["bus"], "USB");
    // Device data only: nothing about the run, the host, or the transport.
    for (const auto& [key, value] : parsed[0].items())
        for (const char* forbidden : {"elapsed", "host", "bus_address", "daemon", "timestamp"})
            EXPECT_NE(key, forbidden) << key;
    // Diagnostics never share the channel with results.
    EXPECT_TRUE(first.err.empty()) << first.err;
}

// task 6.6: `show` with no match is kNotFound, the code the exit table already
// has for "no such object" — no new code is introduced.
TEST(CliDevices, ShowWithNoMatchExitsNotFound) {
    Inventory f;
    f.enumerator.devices = {mouse()};
    auto r = f.invoke({"devices", "show", "dev-absent"});
    EXPECT_EQ(r.code, cli::kNotFound);
    EXPECT_TRUE(r.out.empty()) << r.out;
    EXPECT_NE(r.err.find("no device matches"), std::string::npos) << r.err;

    auto missingArg = f.invoke({"devices", "show"});
    EXPECT_EQ(missingArg.code, cli::kUsage);
}

// task 5a.5: `show` emits the shared detail fields under the shared labels, in
// the shared order — and no raw platform key reaches the output.
TEST(CliDevices, ShowEmitsSharedDetailFieldsWithSharedLabels) {
    Inventory f;
    auto d = mouse();
    d.properties[std::string(
        devmgr::core::detailFieldKey(devmgr::core::DetailField::Manufacturer))] = "Logitech";
    d.properties[std::string(devmgr::core::detailFieldKey(devmgr::core::DetailField::Class))] =
        "HIDClass";
    d.properties["DEVPKEY_Device_Manufacturer"] =  // native-key-guard: allow
        "should never be rendered";
    f.enumerator.devices = {d};

    auto r = f.invoke({"devices", "show", "dev-1"});
    ASSERT_EQ(r.code, cli::kOk);
    const auto manufacturer = r.out.find("Manufacturer: Logitech");
    const auto klass = r.out.find("Class: HIDClass");
    EXPECT_NE(manufacturer, std::string::npos) << r.out;
    EXPECT_NE(klass, std::string::npos) << r.out;
    EXPECT_LT(manufacturer, klass) << "detail fields out of shared order:\n" << r.out;
    EXPECT_EQ(r.out.find("DEVPKEY"), std::string::npos) << r.out;
    EXPECT_EQ(r.out.find("should never be rendered"), std::string::npos) << r.out;
}

// task 6.9: a platform with no enumerator does not advertise the verbs and does
// not pretend to run them.
TEST(CliDevices, InventoryVerbsAreGatedOnTheEnumerationCapability) {
    Inventory f;
    f.enumerationImplemented = false;
    f.enumerator.devices = {mouse()};

    auto refused = f.invoke({"devices", "list"});
    EXPECT_EQ(refused.code, cli::kUsage);
    EXPECT_EQ(f.enumerator.calls, 0) << "called a backend the platform does not implement";
    EXPECT_NE(refused.err.find("not available on this platform"), std::string::npos) << refused.err;
    EXPECT_EQ(refused.err.find("devmgr devices"), std::string::npos)
        << "usage advertised a verb this platform refuses:\n"
        << refused.err;

    // ...and where it IS implemented, usage lists it.
    Inventory capable;
    auto listed = capable.invoke({});
    EXPECT_NE(listed.err.find("devmgr devices"), std::string::npos) << listed.err;
}

// ---- Checkpoint 3: devices list --filter and --view (cli-inventory spec) ----

TEST(CliList, MalformedNewOptionsFailBeforeEnumerationOrChannelUse) {
    struct BadCase {
        std::vector<std::string> args;
        std::string expectedErr;
    };
    const std::vector<BadCase> cases = {
        {{"devices", "list", "--view"}, "devmgr: --view needs a value\n"},
        {{"devices", "list", "--view", "--json"}, "devmgr: --view needs a value\n"},
        {{"devices", "list", "--filter"}, "devmgr: --filter needs a value\n"},
        {{"devices", "list", "--filter", "-x"}, "devmgr: --filter needs a value\n"},
        {{"devices", "list", "--view", "bus", "--view", "driver"},
         "devmgr: --view may only be specified once\n"},
        {{"devices", "list", "--filter", "a", "--filter", "b"},
         "devmgr: --filter may only be specified once\n"},
        {{"devices", "list", "--view", "Driver"},
         "devmgr: --view must be bus, type, connection, or driver\n"},
        {{"devices", "list", "--view", "bogus"},
         "devmgr: --view must be bus, type, connection, or driver\n"},
        {{"devices", "list", "--view", ""},
         "devmgr: --view must be bus, type, connection, or driver\n"},
    };
    for (const auto& c : cases) {
        Inventory f;
        f.enumerator.devices = {mouse()};
        const auto before = f.enumerator.devices;
        auto r = f.invoke(c.args);
        EXPECT_EQ(r.code, cli::kUsage) << c.expectedErr;
        EXPECT_TRUE(r.out.empty()) << r.out;
        EXPECT_EQ(r.err, c.expectedErr);
        EXPECT_EQ(f.enumerator.calls, 0);
        EXPECT_EQ(f.channel.calls, 0);
        EXPECT_EQ(f.enumerator.devices, before);
    }
}

TEST(CliList, FlatFilterPreservesUnsortedOrderAndLegacyJsonAndIdempotentJson) {
    Inventory f;
    // Deliberately unsorted enumeration order (USB parent, USB child, PCI zeta, PCI alpha).
    auto parent = mouse();
    parent.id = devmgr::core::DeviceId{"usb-p"};
    parent.name = "Logitech Hub";
    parent.boundDriver = "usb";
    parent.nativeId = "/sys/devices/pci0000:00/usb1/1-1";

    auto child = mouse();
    child.id = devmgr::core::DeviceId{"usb-c"};
    child.name = "HID Mouse";
    child.boundDriver = "usbhid";
    child.parent = parent.id;
    child.nativeId = "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0";
    child.hardwareId = "usb:v046DpC52Bic03";

    devmgr::core::Device pciZ;
    pciZ.id = devmgr::core::DeviceId{"pci-z"};
    pciZ.bus = devmgr::core::BusType::Pci;
    pciZ.name = "Zeta NIC";
    pciZ.status = devmgr::core::DeviceStatus::Active;
    pciZ.boundDriver = "e1000e";

    devmgr::core::Device pciA;
    pciA.id = devmgr::core::DeviceId{"pci-a"};
    pciA.bus = devmgr::core::BusType::Pci;
    pciA.name = "Alpha NIC";
    pciA.status = devmgr::core::DeviceStatus::Active;
    pciA.boundDriver = "e1000e";

    f.enumerator.devices = {parent, child, pciZ, pciA};
    const auto snapshotBefore = f.enumerator.devices;

    // Empty filter produces identical bytes to no filter, and repeated --json is idempotent.
    const auto plain = f.invoke({"devices", "list"});
    const auto emptyFilter = f.invoke({"devices", "list", "--filter", ""});
    EXPECT_EQ(plain.code, cli::kOk);
    EXPECT_EQ(plain.out, emptyFilter.out);
    EXPECT_TRUE(plain.err.empty());

    const auto jsonOne = f.invoke({"devices", "list", "--json"});
    const auto jsonTwo = f.invoke({"devices", "list", "--json", "--json"});
    EXPECT_EQ(jsonOne.code, cli::kOk);
    EXPECT_EQ(jsonOne.out, jsonTwo.out);

    // Flat --filter preserves original unsorted order (pci-z before pci-a), no grouping/omission.
    const auto flatHuman = f.invoke({"devices", "list", "--filter", "e1000e"});
    EXPECT_EQ(flatHuman.code, cli::kOk);
    EXPECT_TRUE(flatHuman.err.empty());
    EXPECT_EQ(flatHuman.out,
              "Zeta NIC  [PCI]  Active  pci-z\n"
              "Alpha NIC  [PCI]  Active  pci-a\n");

    const auto flatJson = f.invoke({"devices", "list", "--json", "--filter", "Logitech Hub"});
    EXPECT_EQ(flatJson.code, cli::kOk);
    EXPECT_TRUE(flatJson.err.empty());
    const auto arr = nlohmann::json::parse(flatJson.out);
    ASSERT_TRUE(arr.is_array());
    ASSERT_EQ(arr.size(), 2U);
    EXPECT_EQ(arr[0]["id"], "usb-p");  // parent NOT omitted in flat mode
    EXPECT_EQ(arr[1]["id"], "usb-c");
    EXPECT_EQ(arr[1]["name"], "HID Mouse");  // no suffix in flat mode or JSON

    // Filter text is NOT trimmed: trailing space does not match "e1000e".
    const auto untrimmed = f.invoke({"devices", "list", "--filter", "e1000e "});
    EXPECT_EQ(untrimmed.code, cli::kOk);
    EXPECT_EQ(untrimmed.out, "No devices match \"e1000e \"\n");
    EXPECT_TRUE(untrimmed.err.empty());

    EXPECT_EQ(f.channel.calls, 0);
    EXPECT_EQ(f.enumerator.devices, snapshotBefore);
}

TEST(CliList, GroupedDriverHumanAndJsonPinSchemasOrderAndDuplicateNoDriver) {
    Inventory f;
    auto parent = mouse();
    parent.id = devmgr::core::DeviceId{"usb-p"};
    parent.name = "Logitech Hub";
    parent.boundDriver = "usb";
    parent.nativeId = "/sys/devices/pci0000:00/usb1/1-1";
    parent.hardwareId = "usb:v046DpC52BPARENT";

    auto child = mouse();
    child.id = devmgr::core::DeviceId{"usb-c"};
    child.name = "HID Mouse";
    child.boundDriver = "usbhid";
    child.parent = parent.id;
    child.nativeId = "/sys/devices/pci0000:00/usb1/1-1/1-1:1.0";
    child.hardwareId = "usb:v046DpC52Bic03";

    devmgr::core::Device litNoDriver;
    litNoDriver.id = devmgr::core::DeviceId{"d-lit"};
    litNoDriver.bus = devmgr::core::BusType::Platform;
    litNoDriver.name = "Literal Dev";
    litNoDriver.status = devmgr::core::DeviceStatus::Active;
    litNoDriver.boundDriver = "No driver";

    devmgr::core::Device absentDriver;
    absentDriver.id = devmgr::core::DeviceId{"d-abs"};
    absentDriver.bus = devmgr::core::BusType::Platform;
    absentDriver.name = "Absent Dev";
    absentDriver.status = devmgr::core::DeviceStatus::Active;

    devmgr::core::Device emptyDriver;
    emptyDriver.id = devmgr::core::DeviceId{"d-emp"};
    emptyDriver.bus = devmgr::core::BusType::Platform;
    emptyDriver.name = "Empty Dev";
    emptyDriver.status = devmgr::core::DeviceStatus::Active;
    emptyDriver.boundDriver = "";

    f.enumerator.devices = {parent, child, emptyDriver, absentDriver, litNoDriver};

    // Human Driver output: omits parent, suffixes child before identity, groups ordered.
    const auto human = f.invoke({"devices", "list", "--view", "driver"});
    EXPECT_EQ(human.code, cli::kOk);
    EXPECT_TRUE(human.err.empty());
    EXPECT_EQ(human.out,
              "── No driver ──\n"
              "  Literal Dev  [Platform]  Active  d-lit\n"
              "── usbhid ──\n"
              "  HID Mouse — Logitech Hub  (046d:c52b · 1-1:1.0)  [USB]  Active  usb-c\n"
              "── No driver ──\n"
              "  Absent Dev  [Platform]  Active  d-abs\n"
              "  Empty Dev  [Platform]  Active  d-emp\n");

    // Grouped JSON: exact schema, unmodified device objects, distinct duplicate "No driver" groups.
    const auto groupedJson = f.invoke({"devices", "list", "--json", "--view", "driver"});
    EXPECT_EQ(groupedJson.code, cli::kOk);
    EXPECT_TRUE(groupedJson.err.empty());
    const auto groups = nlohmann::json::parse(groupedJson.out);
    ASSERT_TRUE(groups.is_array());
    ASSERT_EQ(groups.size(), 3U);

    EXPECT_EQ(groups[0]["group"], "No driver");
    ASSERT_EQ(groups[0]["devices"].size(), 1U);
    EXPECT_EQ(groups[0]["devices"][0]["id"], "d-lit");
    EXPECT_EQ(groups[0]["devices"][0]["driver"], "No driver");

    EXPECT_EQ(groups[1]["group"], "usbhid");
    ASSERT_EQ(groups[1]["devices"].size(), 1U);
    EXPECT_EQ(groups[1]["devices"][0]["id"], "usb-c");
    EXPECT_EQ(groups[1]["devices"][0]["name"], "HID Mouse");  // NOT suffixed in JSON

    EXPECT_EQ(groups[2]["group"], "No driver");
    ASSERT_EQ(groups[2]["devices"].size(), 2U);
    EXPECT_EQ(groups[2]["devices"][0]["id"], "d-abs");
    EXPECT_FALSE(groups[2]["devices"][0].contains("driver"));  // absent stays absent
    EXPECT_EQ(groups[2]["devices"][1]["id"], "d-emp");
    ASSERT_TRUE(groups[2]["devices"][1].contains("driver"));
    EXPECT_EQ(groups[2]["devices"][1]["driver"], "");  // present-empty stays ""

    // Parent-only filter retains parent under usb in Driver view.
    const auto parentOnly =
        f.invoke({"devices", "list", "--filter", "C52BPARENT", "--view", "driver"});
    EXPECT_EQ(parentOnly.code, cli::kOk);
    EXPECT_EQ(parentOnly.out,
              "── usb ──\n"
              "  Logitech Hub  (046d:c52b · 1-1)  [USB]  Active  usb-p\n");

    // Explicit --view bus opts into grouped output in both human and JSON.
    const auto busJson = f.invoke({"devices", "list", "--view", "bus", "--json"});
    EXPECT_EQ(busJson.code, cli::kOk);
    const auto busGroups = nlohmann::json::parse(busJson.out);
    ASSERT_TRUE(busGroups.is_array());
    ASSERT_EQ(busGroups.size(), 2U);
    EXPECT_EQ(busGroups[0]["group"], "USB");
    EXPECT_EQ(busGroups[1]["group"], "Platform");

    // --view type groups by functional category; --view connection indents children under parents.
    const auto typeOut = f.invoke({"devices", "list", "--view", "type"});
    EXPECT_EQ(typeOut.code, cli::kOk);
    EXPECT_NE(typeOut.out.find("── Input & Camera ──"), std::string::npos) << typeOut.out;
    EXPECT_NE(typeOut.out.find("HID Mouse"), std::string::npos) << typeOut.out;

    const auto connOut = f.invoke({"devices", "list", "--view", "connection"});
    EXPECT_EQ(connOut.code, cli::kOk);
    EXPECT_NE(connOut.out.find("  Logitech Hub"), std::string::npos) << connOut.out;
    EXPECT_NE(connOut.out.find("    HID Mouse"), std::string::npos) << connOut.out;

    EXPECT_EQ(f.channel.calls, 0);
}

TEST(CliList, EmptyInventoryNoMatchAndEnumerationFailureBehavior) {
    // Empty inventory with filter -> "(no devices)\n" (human) and "[]\n" (JSON).
    {
        Inventory empty;
        const auto h = empty.invoke({"devices", "list", "--filter", "foo", "--view", "driver"});
        EXPECT_EQ(h.code, cli::kOk);
        EXPECT_EQ(h.out, "(no devices)\n");
        EXPECT_TRUE(h.err.empty());

        const auto j =
            empty.invoke({"devices", "list", "--filter", "foo", "--view", "driver", "--json"});
        EXPECT_EQ(j.code, cli::kOk);
        EXPECT_EQ(j.out, "[]\n");
        EXPECT_TRUE(j.err.empty());
    }

    // Nonempty inventory with no match -> `No devices match "<text>"\n` (human) and "[]\n" (JSON).
    {
        Inventory f;
        f.enumerator.devices = {mouse()};
        const auto h = f.invoke({"devices", "list", "--filter", "nope", "--view", "driver"});
        EXPECT_EQ(h.code, cli::kOk);
        EXPECT_EQ(h.out, "No devices match \"nope\"\n");
        EXPECT_TRUE(h.err.empty());

        const auto j = f.invoke({"devices", "list", "--filter", "nope", "--json"});
        EXPECT_EQ(j.code, cli::kOk);
        EXPECT_EQ(j.out, "[]\n");
        EXPECT_TRUE(j.err.empty());
    }

    // Enumeration failure still returns kFailed with empty stdout.
    {
        Inventory failing;
        failing.enumerator.failure = Error{Error::Code::Io, "udev broken"};
        const auto r = failing.invoke({"devices", "list", "--view", "driver", "--json"});
        EXPECT_EQ(r.code, cli::kFailed);
        EXPECT_TRUE(r.out.empty());
        EXPECT_EQ(r.err, "devmgr: cannot read devices: udev broken\n");
    }
}

TEST(CliShowDiagnostics, PrintsPcieIommuProblemAndJsonDiagnostics) {
    Inventory f;
    devmgr::core::Device gpu;
    gpu.id = devmgr::core::DeviceId{"pci-gpu"};
    gpu.bus = devmgr::core::BusType::Pci;
    gpu.name = "AMD Radeon GPU";
    gpu.status = devmgr::core::DeviceStatus::Error;
    gpu.pcieLink = devmgr::core::PcieLink{.currentWidth = 8,
                                          .maxWidth = 16,
                                          .currentSpeedTenthsGt = 80,
                                          .maxSpeedTenthsGt = 160,
                                          .upstreamMaxWidth = 16,
                                          .upstreamMaxSpeedTenthsGt = 160,
                                          .powerState = devmgr::core::PciePowerState::D0};
    gpu.iommuGroup = devmgr::core::IommuGroupRef{.groupId = 7, .memberCount = 2};
    gpu.problem = devmgr::core::ProblemDiagnostic{
        .code = 43, .summary = "Code 43: Device stopped", .guidance = "Check hardware health."};

    devmgr::core::Device audio;
    audio.id = devmgr::core::DeviceId{"pci-aud"};
    audio.bus = devmgr::core::BusType::Pci;
    audio.name = "HDMI Audio";
    audio.iommuGroup = devmgr::core::IommuGroupRef{.groupId = 7, .memberCount = 2};

    f.enumerator.devices = {gpu, audio};

    const auto human = f.invoke({"devices", "show", "pci-gpu"});
    EXPECT_EQ(human.code, cli::kOk);
    EXPECT_NE(human.out.find("Problem:  Code 43: Device stopped"), std::string::npos) << human.out;
    EXPECT_NE(human.out.find("PCIe status: Degraded"), std::string::npos) << human.out;
    EXPECT_NE(human.out.find("IOMMU group: Group 7 (2 devices)"), std::string::npos) << human.out;
    EXPECT_NE(human.out.find("IOMMU peers: HDMI Audio"), std::string::npos) << human.out;

    const auto j = f.invoke({"devices", "show", "pci-gpu", "--json"});
    EXPECT_EQ(j.code, cli::kOk);
    const auto parsed = nlohmann::json::parse(j.out);
    ASSERT_TRUE(parsed.contains("diagnostics"));
    EXPECT_EQ(parsed["diagnostics"]["problem"]["code"], 43);
    EXPECT_EQ(parsed["diagnostics"]["iommuGroup"]["groupId"], 7);
}

TEST(CliDevicesLog, DirectReadPermissionFallbackJsonAndUnsupportedPlatform) {
    struct StubKernelLog final : devmgr::pal::IKernelLog {
        int calls = 0;
        devmgr::core::KernelLogQuery lastQuery;
        devmgr::core::Result<devmgr::core::KernelLogReply> next = devmgr::core::KernelLogReply{};
        devmgr::core::Result<devmgr::core::KernelLogReply> readDeviceLogs(
            const std::string&, const devmgr::core::KernelLogQuery& q) override {
            ++calls;
            lastQuery = q;
            return next;
        }
    };

    FakeChannel ch;
    FakeEnumerator enumerator;
    enumerator.devices = {mouse()};
    StubKernelLog klog;

    // 1. Direct read succeeds without touching channel.
    {
        devmgr::core::KernelLogReply r;
        devmgr::core::KernelLogRecord rec;
        rec.seq = 120;
        rec.priority = 6;
        rec.timestampUs = 2500000;
        rec.text = "usb connected";
        rec.deviceKey = "+usb:1-2";
        r.records.push_back(rec);
        r.meta.nextSeq = 120;
        klog.next = r;

        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true,
                                                .privilegedChannel = true,
                                                .kernelLog = true},
                               .kernelLog = klog};
        const int code = cli::run(ctx, {"devices", "log", "dev-1", "--limit", "50"}, out, err);
        EXPECT_EQ(code, cli::kOk) << err.str();
        EXPECT_NE(out.str().find("usb connected"), std::string::npos);
        EXPECT_NE(out.str().find("Next cursor: 120"), std::string::npos);
        EXPECT_EQ(klog.lastQuery.limit, 50U);
        EXPECT_TRUE(klog.lastQuery.fromStart);
        EXPECT_TRUE(ch.logPaths.empty());
    }

    // 2. Permission error falls back to privileged channel with interactive=true, and --json works.
    {
        klog.next = devmgr::core::makeError(Error::Code::Permission, "EPERM");
        devmgr::core::KernelLogReply daemonReply;
        devmgr::core::KernelLogRecord rec;
        rec.seq = 125;
        rec.priority = 4;
        rec.text = "from daemon";
        rec.deviceKey = "+usb:1-2";
        daemonReply.records.push_back(rec);
        daemonReply.meta.nextSeq = 125;
        ch.logReply = daemonReply;

        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true,
                                                .privilegedChannel = true,
                                                .kernelLog = true},
                               .kernelLog = klog};
        const int code =
            cli::run(ctx, {"devices", "log", "dev-1", "--after", "120", "--json"}, out, err);
        EXPECT_EQ(code, cli::kOk) << err.str();
        ASSERT_EQ(ch.logPaths.size(), 1U);
        EXPECT_EQ(ch.logPaths[0], "/sys/devices/pci0000:00/usb1/1-2");
        EXPECT_FALSE(ch.logQueries[0].fromStart);
        EXPECT_EQ(ch.logQueries[0].afterSeq, 120ULL);
        EXPECT_TRUE(ch.logInteractiveFlags[0]);

        const auto parsed = nlohmann::json::parse(out.str());
        ASSERT_EQ(parsed["records"].size(), 1U);
        EXPECT_EQ(parsed["records"][0]["text"], "from daemon");
        EXPECT_EQ(parsed["meta"]["next_seq"], 125ULL);
    }

    // 3. Unsupported platform refuses cleanly without touching klog or channel.
    {
        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true, .kernelLog = false},
                               .kernelLog = klog};
        const int code = cli::run(ctx, {"devices", "log", "dev-1"}, out, err);
        EXPECT_EQ(code, cli::kFailed);
        EXPECT_NE(err.str().find("not available on this platform"), std::string::npos);
    }

    // 4. --limit 0 is a usage error.
    {
        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true, .kernelLog = true},
                               .kernelLog = klog};
        const int code = cli::run(ctx, {"devices", "log", "dev-1", "--limit", "0"}, out, err);
        EXPECT_EQ(code, cli::kUsage);
    }
}

TEST(CliDoctor, ReportsHealthyAndDegradedStatesWithoutRequiringDaemon) {
    struct StubSystemInfo final : devmgr::pal::ISystemInfo {
        devmgr::core::Result<Info> query() override {
            Info i;
            i.osVersion = "Arch Linux";
            i.kernelVersion = "6.12.0";
            i.secureBoot = true;
            i.lockdownMode = "integrity";
            i.rebootPending = false;
            return i;
        }
    };

    FakeChannel ch;
    ch.list = {meta(id64("abcd"), SnapshotTrigger::Manual, "", "baseline")};
    FakeEnumerator enumerator;
    devmgr::core::Device gpu;
    gpu.id = devmgr::core::DeviceId{"pci-gpu"};
    gpu.bus = devmgr::core::BusType::Pci;
    gpu.name = "GPU";
    gpu.pcieLink = devmgr::core::PcieLink{.currentWidth = 4,
                                          .maxWidth = 16,
                                          .currentSpeedTenthsGt = 80,
                                          .maxSpeedTenthsGt = 160,
                                          .upstreamMaxWidth = 16,
                                          .upstreamMaxSpeedTenthsGt = 160,
                                          .powerState = devmgr::core::PciePowerState::D0};
    gpu.aliasModules = std::vector<std::string>{"amdgpu"};
    enumerator.devices = {gpu};
    StubSystemInfo sysInfo;

    // 1. Healthy host with --json.
    {
        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true,
                                                .privilegedChannel = true,
                                                .systemInfo = true,
                                                .kernelLog = true},
                               .systemInfo = sysInfo};
        const int code = cli::run(ctx, {"doctor", "--json"}, out, err);
        EXPECT_EQ(code, cli::kOk) << err.str();
        const auto parsed = nlohmann::json::parse(out.str());
        EXPECT_EQ(parsed["system"]["os_version"], "Arch Linux");
        EXPECT_EQ(parsed["system"]["secure_boot"], "enabled");
        EXPECT_EQ(parsed["daemon"]["state"], "reachable");
        EXPECT_EQ(parsed["daemon"]["snapshot_count"], 1U);
        EXPECT_EQ(parsed["devices"]["total"], 1U);
        EXPECT_EQ(parsed["devices"]["pcie_degraded"], 1U);
        EXPECT_EQ(parsed["devices"]["unbound_with_candidate_module"], 1U);
    }

    // 2. Daemon unreachable -> doctor still succeeds (rescue mode) and reports local inventory.
    {
        ch.listError = Error{Error::Code::Busy, "helper timed out"};
        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true,
                                                .privilegedChannel = true,
                                                .systemInfo = true},
                               .systemInfo = sysInfo};
        const int code = cli::run(ctx, {"doctor"}, out, err);
        EXPECT_EQ(code, cli::kOk) << err.str();
        EXPECT_NE(out.str().find("unreachable"), std::string::npos);
        EXPECT_NE(out.str().find("Total:        1"), std::string::npos);
    }

    // 3. Enumeration failure returns kFailed.
    {
        enumerator.failure = Error{Error::Code::Io, "sysfs unreadable"};
        std::ostringstream out;
        std::ostringstream err;
        const cli::Context ctx{.channel = ch,
                               .enumerator = enumerator,
                               .capabilities = {.deviceEnumeration = true},
                               .systemInfo = sysInfo};
        const int code = cli::run(ctx, {"doctor"}, out, err);
        EXPECT_EQ(code, cli::kFailed);
        EXPECT_NE(out.str().find("sysfs unreadable"), std::string::npos);
    }
}

TEST(CliExpandedTierA, ReportHistoryDriversModulesAndUpdatesWorkOffline) {
    struct StubDrivers final : devmgr::pal::IDriverManager {
        devmgr::core::Result<std::vector<devmgr::core::Driver>> driversFor(
            const devmgr::core::Device&) override {
            return std::vector<devmgr::core::Driver>{};
        }
        devmgr::core::Result<void> loadModule(const std::string&) override { return {}; }
        devmgr::core::Result<void> unloadModule(const std::string&) override { return {}; }
        devmgr::core::Result<std::vector<devmgr::core::LoadedModule>> listLoadedModules() override {
            devmgr::core::LoadedModule m;
            m.name = "amdgpu";
            m.sizeBytes = 1024;
            m.refCount = 2;
            return std::vector<devmgr::core::LoadedModule>{m};
        }
        devmgr::core::Result<devmgr::core::Driver> moduleInfo(const std::string& name) override {
            devmgr::core::Driver d;
            d.name = name;
            d.version = "6.12";
            d.loaded = true;
            d.isSigned = true;
            d.signer = "Build key";
            return d;
        }
        devmgr::core::Result<devmgr::core::ModprobeInfo> modprobeInfo(const std::string&) override {
            return devmgr::core::ModprobeInfo{};
        }
        devmgr::core::Result<std::vector<std::string>> devicesUsingModule(
            const std::string&) override {
            return std::vector<std::string>{};
        }
    };

    CountingChannel ch;
    FakeEnumerator enumerator;
    devmgr::core::Device d = mouse();
    d.serial = "SENSITIVE-999";
    d.aliasModules = std::vector<std::string>{"usbhid"};
    enumerator.devices = {d};
    StubDrivers drivers;

    const cli::Context ctx{.channel = ch,
                           .enumerator = enumerator,
                           .capabilities = {.deviceEnumeration = true, .driverManagement = true},
                           .drivers = drivers};

    // A02: report redacts serial by default.
    {
        std::ostringstream out, err;
        EXPECT_EQ(cli::run(ctx, {"report", "--format", "json"}, out, err), cli::kOk) << err.str();
        const auto parsed = nlohmann::json::parse(out.str());
        EXPECT_TRUE(parsed["redacted"].get<bool>());
        EXPECT_EQ(parsed["devices"][0]["serial"], "[REDACTED:serial]");
    }

    // A08: devices drivers --issues-only flags unbound device with candidate module.
    {
        std::ostringstream out, err;
        EXPECT_EQ(cli::run(ctx, {"devices", "drivers", "--issues-only", "--json"}, out, err),
                  cli::kOk);
        const auto parsed = nlohmann::json::parse(out.str());
        ASSERT_EQ(parsed.size(), 1U);
        EXPECT_EQ(parsed[0]["driver_state"], "unbound-module-available");
    }

    // A12: modules list / show work offline without channel.
    {
        std::ostringstream out, err;
        EXPECT_EQ(cli::run(ctx, {"modules", "list", "--json"}, out, err), cli::kOk);
        const auto parsed = nlohmann::json::parse(out.str());
        ASSERT_EQ(parsed.size(), 1U);
        EXPECT_EQ(parsed[0]["name"], "amdgpu");

        std::ostringstream out2, err2;
        EXPECT_EQ(cli::run(ctx, {"modules", "show", "amdgpu"}, out2, err2), cli::kOk);
        EXPECT_NE(out2.str().find("Signer:      Build key"), std::string::npos);
    }

    // A03: history capture + list + diff against live hardware.
    {
        const std::string storeDir = "/tmp/devmgr-cli-hist-" +
                                     std::to_string(static_cast<unsigned long>(std::time(nullptr)));
        std::ostringstream out1, err1;
        EXPECT_EQ(cli::run(ctx, {"history", "capture", "--store", storeDir}, out1, err1), cli::kOk)
            << err1.str();

        std::ostringstream out2, err2;
        EXPECT_EQ(cli::run(ctx, {"history", "list", "--store", storeDir, "--json"}, out2, err2),
                  cli::kOk);
        EXPECT_EQ(nlohmann::json::parse(out2.str()).size(), 1U);

        enumerator.devices[0].boundDriver = "usbhid";
        std::ostringstream out3, err3;
        EXPECT_EQ(cli::run(ctx, {"history", "diff", "--store", storeDir}, out3, err3), cli::kOk)
            << err3.str();
        EXPECT_NE(out3.str().find("driver: (none) -> usbhid"), std::string::npos);
        std::error_code ec;
        std::filesystem::remove_all(storeDir, ec);
    }

    // A12: updates list with no providers emits [].
    {
        std::ostringstream out, err;
        EXPECT_EQ(cli::run(ctx, {"updates", "list", "--json"}, out, err), cli::kOk);
        EXPECT_EQ(out.str(), "[]\n");
    }

    EXPECT_EQ(ch.calls, 0);
}
