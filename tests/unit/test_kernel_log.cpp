#include <cstdint>
#include <limits>
#include <string>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_log_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/core/kernel_log.hpp"
#include "devmgr/pal/backend_set.hpp"
#include "devmgr/pal/capabilities.hpp"
#include "devmgr/pal/refusing_backends.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_pal.hpp"
#include "fakes/fake_privileged_channel.hpp"
#include "fakes/inline_ui_dispatcher.hpp"

using namespace devmgr;
using devmgr::core::Error;
using devmgr::core::KernelLogQuery;
using devmgr::core::KernelLogRecord;
using devmgr::core::KernelLogReply;
using devmgr::core::KmsgScanAccumulator;

namespace {

class StubKernelLog final : public pal::IKernelLog {
   public:
    core::Result<KernelLogReply> readDeviceLogs(const std::string& deviceNativeId,
                                                const KernelLogQuery& query) override {
        ++calls;
        lastNativeId = deviceNativeId;
        lastQuery = query;
        return next;
    }

    int calls = 0;
    std::string lastNativeId;
    KernelLogQuery lastQuery;
    core::Result<KernelLogReply> next = KernelLogReply{};
};

KernelLogRecord makeRec(std::uint64_t seq, std::string text, std::string key = "+pci:0000:00:14.0",
                        std::uint32_t prio = 6) {
    KernelLogRecord r;
    r.seq = seq;
    r.priority = prio;
    r.facility = 1;
    r.timestampUs = seq * 1000ULL;
    r.text = std::move(text);
    r.deviceKey = std::move(key);
    return r;
}

}  // namespace

TEST(KernelLogParserTest, ParsesStandardKmsgRecordWithContinuationLines) {
    const std::string raw =
        "30,412,12345678,-;xhci_hcd 0000:00:14.0: new USB bus\\x0aregistered\n"
        " SUBSYSTEM=pci\n"
        " DEVICE=+pci:0000:00:14.0\n";
    const auto parsed = core::parseKmsgRecord(raw);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->priority, 6U);  // 30 & 7
    EXPECT_EQ(parsed->facility, 3U);  // 30 >> 3
    EXPECT_EQ(parsed->seq, 412ULL);
    EXPECT_EQ(parsed->timestampUs, 12345678ULL);
    EXPECT_EQ(parsed->text, "xhci_hcd 0000:00:14.0: new USB bus\\x0aregistered");
    EXPECT_EQ(parsed->deviceKey, "+pci:0000:00:14.0");
}

TEST(KernelLogParserTest, ParsesNetAndBlockDeviceKeys) {
    const auto netRec = core::parseKmsgRecord("6,10,500,-;link up\n DEVICE=n4\n");
    ASSERT_TRUE(netRec.has_value());
    EXPECT_EQ(netRec->deviceKey, "n4");

    const auto blkRec = core::parseKmsgRecord("4,11,600,-;sector read\n DEVICE=b259:0\n");
    ASSERT_TRUE(blkRec.has_value());
    EXPECT_EQ(blkRec->deviceKey, "b259:0");
    EXPECT_EQ(blkRec->priority, 4U);
    EXPECT_STREQ(core::kernelLogPriorityLabel(blkRec->priority), "warn");
}

TEST(KernelLogParserTest, RejectsMalformedRecords) {
    EXPECT_FALSE(core::parseKmsgRecord("").has_value());
    EXPECT_FALSE(core::parseKmsgRecord("no-semicolon-here").has_value());
    EXPECT_FALSE(core::parseKmsgRecord("bad,1,2,-;msg").has_value());
    EXPECT_FALSE(core::parseKmsgRecord("6,1;missing-fields").has_value());
}

TEST(KmsgAccumulatorTest, InitialScanKeepsNewestTailOldestFirstAndSetsTruncated) {
    const std::unordered_set<std::string> keys{"+pci:0000:00:14.0"};
    KernelLogQuery q{.afterSeq = 0, .fromStart = true, .limit = 2};
    KmsgScanAccumulator acc(q, keys);
    acc.feedRecord(makeRec(10, "m1"));
    acc.feedRecord(makeRec(11, "other", "+pci:0000:00:1f.0"));
    acc.feedRecord(makeRec(12, "m2"));
    acc.feedRecord(makeRec(13, "m3"));

    const auto reply = acc.finish();
    ASSERT_EQ(reply.records.size(), 2U);
    EXPECT_EQ(reply.records[0].seq, 12ULL);
    EXPECT_EQ(reply.records[1].seq, 13ULL);
    EXPECT_TRUE(reply.meta.truncated);
    EXPECT_FALSE(reply.meta.lost);
    EXPECT_EQ(reply.meta.firstAvailableSeq, 10ULL);
    ASSERT_TRUE(reply.meta.nextSeq.has_value());
    EXPECT_EQ(*reply.meta.nextSeq, 13ULL);
}

TEST(KmsgAccumulatorTest, InitialScanZeroRecordsOmitsNextSeqWhileRealSeqZeroKeepsIt) {
    const std::unordered_set<std::string> keys{"+pci:0000:00:14.0"};
    {
        KmsgScanAccumulator emptyAcc(KernelLogQuery{.fromStart = true, .limit = 10}, keys);
        const auto reply = emptyAcc.finish();
        EXPECT_TRUE(reply.records.empty());
        EXPECT_FALSE(reply.meta.nextSeq.has_value());
        EXPECT_EQ(reply.meta.firstAvailableSeq, 0ULL);
    }
    {
        KmsgScanAccumulator seqZeroAcc(KernelLogQuery{.fromStart = true, .limit = 10}, keys);
        seqZeroAcc.feedRecord(makeRec(0, "boot-0"));
        const auto reply = seqZeroAcc.finish();
        ASSERT_EQ(reply.records.size(), 1U);
        ASSERT_TRUE(reply.meta.nextSeq.has_value());
        EXPECT_EQ(*reply.meta.nextSeq, 0ULL);
    }
}

TEST(KmsgAccumulatorTest, IncrementalPagingAdjacent100And101NeverSkipsOrLoops) {
    const std::unordered_set<std::string> keys{"+pci:0000:00:14.0"};
    // First page after seq 99 with limit=1: records 100 and 101 both match.
    // Must return [100], truncated=true, nextSeq=100 (NOT 101!).
    KmsgScanAccumulator p1(KernelLogQuery{.afterSeq = 99, .fromStart = false, .limit = 1}, keys);
    p1.feedRecord(makeRec(99, "already-seen"));
    p1.feedRecord(makeRec(100, "first-new"));
    p1.feedRecord(makeRec(101, "second-new"));
    const auto r1 = p1.finish();
    ASSERT_EQ(r1.records.size(), 1U);
    EXPECT_EQ(r1.records[0].seq, 100ULL);
    EXPECT_TRUE(r1.meta.truncated);
    ASSERT_TRUE(r1.meta.nextSeq.has_value());
    EXPECT_EQ(*r1.meta.nextSeq, 100ULL);
    EXPECT_FALSE(r1.meta.lost);

    // Second page after seq 100 with limit=1 returns [101], truncated=false, nextSeq=101.
    KmsgScanAccumulator p2(
        KernelLogQuery{.afterSeq = *r1.meta.nextSeq, .fromStart = false, .limit = 1}, keys);
    p2.feedRecord(makeRec(99, "already-seen"));
    p2.feedRecord(makeRec(100, "first-new"));
    p2.feedRecord(makeRec(101, "second-new"));
    const auto r2 = p2.finish();
    ASSERT_EQ(r2.records.size(), 1U);
    EXPECT_EQ(r2.records[0].seq, 101ULL);
    EXPECT_FALSE(r2.meta.truncated);
    ASSERT_TRUE(r2.meta.nextSeq.has_value());
    EXPECT_EQ(*r2.meta.nextSeq, 101ULL);
}

TEST(KmsgAccumulatorTest, IncrementalQuietDeviceAdvancesCursorAndEmptyRetainsAfterSeq) {
    const std::unordered_set<std::string> keys{"+pci:0000:00:14.0"};
    // Non-matching newer records still advance nextSeq.
    {
        KmsgScanAccumulator acc(KernelLogQuery{.afterSeq = 50, .fromStart = false, .limit = 10},
                                keys);
        acc.feedRecord(makeRec(50, "old", "+pci:other"));
        acc.feedRecord(makeRec(51, "unrelated-1", "+pci:other"));
        acc.feedRecord(makeRec(55, "unrelated-2", "+pci:other"));
        const auto reply = acc.finish();
        EXPECT_TRUE(reply.records.empty());
        ASSERT_TRUE(reply.meta.nextSeq.has_value());
        EXPECT_EQ(*reply.meta.nextSeq, 55ULL);
        EXPECT_FALSE(reply.meta.lost);
    }
    // No records newer than afterSeq retains afterSeq verbatim.
    {
        KmsgScanAccumulator acc(KernelLogQuery{.afterSeq = 55, .fromStart = false, .limit = 10},
                                keys);
        acc.feedRecord(makeRec(55, "seen", "+pci:other"));
        const auto reply = acc.finish();
        EXPECT_TRUE(reply.records.empty());
        ASSERT_TRUE(reply.meta.nextSeq.has_value());
        EXPECT_EQ(*reply.meta.nextSeq, 55ULL);
    }
}

TEST(KmsgAccumulatorTest, LossDetectionAndUint64MaxOverflowSafety) {
    const std::unordered_set<std::string> keys{"+pci:0000:00:14.0"};
    // Ring wrapped past afterSeq + 1 -> lost = true.
    {
        KmsgScanAccumulator acc(KernelLogQuery{.afterSeq = 10, .fromStart = false, .limit = 10},
                                keys);
        acc.feedRecord(makeRec(12, "gap", "+pci:0000:00:14.0"));
        const auto reply = acc.finish();
        EXPECT_TRUE(reply.meta.lost);
        EXPECT_EQ(reply.meta.firstAvailableSeq, 12ULL);
    }
    // Exact next record (firstAvailable == afterSeq + 1) -> NOT lost.
    {
        KmsgScanAccumulator acc(KernelLogQuery{.afterSeq = 10, .fromStart = false, .limit = 10},
                                keys);
        acc.feedRecord(makeRec(11, "contiguous", "+pci:0000:00:14.0"));
        const auto reply = acc.finish();
        EXPECT_FALSE(reply.meta.lost);
    }
    // UINT64_MAX must never overflow `afterSeq + 1` into 0 and report false loss.
    {
        const std::uint64_t maxSeq = std::numeric_limits<std::uint64_t>::max();
        KmsgScanAccumulator acc(KernelLogQuery{.afterSeq = maxSeq, .fromStart = false, .limit = 10},
                                keys);
        acc.feedRecord(makeRec(100, "old-wrapped", "+pci:0000:00:14.0"));
        const auto reply = acc.finish();
        EXPECT_FALSE(reply.meta.lost);
        ASSERT_TRUE(reply.meta.nextSeq.has_value());
        EXPECT_EQ(*reply.meta.nextSeq, maxSeq);
    }
    // EPIPE during scan sets lost = true in both initial and incremental modes.
    {
        KmsgScanAccumulator acc(KernelLogQuery{.fromStart = true, .limit = 10}, keys);
        acc.markPipeLost();
        acc.feedRecord(makeRec(20, "after-epipe"));
        const auto reply = acc.finish(/*keySetTruncated=*/true);
        EXPECT_TRUE(reply.meta.lost);
        EXPECT_TRUE(reply.meta.keySetTruncated);
    }
}

TEST(KernelLogBufferTest, Client5000CapDropsOldestWithoutTouchingKernelLost) {
    std::vector<KernelLogRecord> buf;
    bool hit = false;
    std::vector<KernelLogRecord> batch;
    for (std::uint64_t i = 0; i < 6; ++i) batch.push_back(makeRec(i, "r" + std::to_string(i)));
    core::appendKernelLogBuffer(buf, batch, hit, /*maxRecords=*/4);
    EXPECT_TRUE(hit);
    ASSERT_EQ(buf.size(), 4U);
    EXPECT_EQ(buf.front().seq, 2ULL);
    EXPECT_EQ(buf.back().seq, 5ULL);
}

TEST(KernelLogJsonTest, SerializesReplyAndOmitsNullNextSeq) {
    KernelLogReply reply;
    reply.records.push_back(makeRec(7, "hello", "+pci:0000:00:14.0", 4));
    reply.meta.nextSeq = 7ULL;
    reply.meta.lost = true;
    reply.meta.truncated = false;
    reply.meta.firstAvailableSeq = 5ULL;
    reply.meta.keySetTruncated = true;

    const auto parsed = nlohmann::json::parse(core::kernelLogReplyToJson(reply));
    ASSERT_EQ(parsed["records"].size(), 1U);
    EXPECT_EQ(parsed["records"][0]["seq"].get<std::uint64_t>(), 7ULL);
    EXPECT_EQ(parsed["records"][0]["priority"].get<std::uint32_t>(), 4U);
    EXPECT_EQ(parsed["records"][0]["device_key"].get<std::string>(), "+pci:0000:00:14.0");
    EXPECT_EQ(parsed["meta"]["next_seq"].get<std::uint64_t>(), 7ULL);
    EXPECT_TRUE(parsed["meta"]["lost"].get<bool>());
    EXPECT_TRUE(parsed["meta"]["key_set_truncated"].get<bool>());

    KernelLogReply empty;
    const auto emptyJson = nlohmann::json::parse(core::kernelLogReplyToJson(empty));
    EXPECT_FALSE(emptyJson["meta"].contains("next_seq"));
}

TEST(ApplicationFacadeKernelLogTest, DirectReadSucceedsWithoutTouchingChannel) {
    test::FakePal pal;
    test::FakePrivilegedChannel channel;
    StubKernelLog klog;
    core::Device d;
    d.id = core::DeviceId{"dev-1"};
    d.nativeId = "/sys/devices/pci0000:00/0000:00:14.0";
    d.name = "xHCI";
    pal.seedDevice(d);

    KernelLogReply expected;
    expected.records.push_back(makeRec(42, "direct-msg"));
    expected.meta.nextSeq = 42ULL;
    klog.next = expected;

    runtime::EventBus bus;
    runtime::TaskScheduler sched(1);
    app::DeviceService service(bus);
    pal::PlatformCapabilities caps{
        .deviceEnumeration = true, .privilegedChannel = true, .kernelLog = true};
    pal::BackendSet backends{.enumerator = pal,
                             .hotplug = pal::refusingHotplugMonitor(),
                             .controller = pal,
                             .drivers = pal,
                             .privileged = channel,
                             .systemInfo = pal::refusingSystemInfo(),
                             .criticality = pal::refusingCriticalityProber(),
                             .kernelLog = klog};
    app::ApplicationFacade facade(backends, caps, sched, bus, service);
    facade.refresh().wait();

    const auto r = facade.readDeviceLogsSync(d.id, KernelLogQuery{}, /*interactive=*/true);
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->records.size(), 1U);
    EXPECT_EQ(r->records[0].text, "direct-msg");
    EXPECT_EQ(klog.calls, 1);
    EXPECT_TRUE(channel.logCalls.empty());
}

TEST(ApplicationFacadeKernelLogTest, PermissionErrorFallsBackToChannelWithInteractiveFlag) {
    test::FakePal pal;
    test::FakePrivilegedChannel channel;
    StubKernelLog klog;
    core::Device d;
    d.id = core::DeviceId{"dev-1"};
    d.nativeId = "/sys/devices/pci0000:00/0000:00:14.0";
    pal.seedDevice(d);

    klog.next = core::makeError(Error::Code::Permission, "EPERM /dev/kmsg");
    KernelLogReply daemonReply;
    daemonReply.records.push_back(makeRec(99, "from-daemon"));
    daemonReply.meta.nextSeq = 99ULL;
    channel.nextKernelLog = daemonReply;

    runtime::EventBus bus;
    runtime::TaskScheduler sched(1);
    app::DeviceService service(bus);
    pal::PlatformCapabilities caps{
        .deviceEnumeration = true, .privilegedChannel = true, .kernelLog = true};
    pal::BackendSet backends{.enumerator = pal,
                             .hotplug = pal::refusingHotplugMonitor(),
                             .controller = pal,
                             .drivers = pal,
                             .privileged = channel,
                             .systemInfo = pal::refusingSystemInfo(),
                             .criticality = pal::refusingCriticalityProber(),
                             .kernelLog = klog};
    app::ApplicationFacade facade(backends, caps, sched, bus, service);
    facade.refresh().wait();

    const auto r = facade.readDeviceLogsSync(d.id, KernelLogQuery{}, /*interactive=*/false);
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->records.size(), 1U);
    EXPECT_EQ(r->records[0].text, "from-daemon");
    ASSERT_EQ(channel.logCalls.size(), 1U);
    EXPECT_EQ(channel.logCalls[0].nativeId, d.nativeId);
    EXPECT_FALSE(channel.logCalls[0].interactive);
}

TEST(ApplicationFacadeKernelLogTest, NonPermissionErrorDoesNotFallBackToChannel) {
    test::FakePal pal;
    test::FakePrivilegedChannel channel;
    StubKernelLog klog;
    core::Device d;
    d.id = core::DeviceId{"dev-1"};
    d.nativeId = "/sys/devices/pci0000:00/0000:00:14.0";
    pal.seedDevice(d);

    klog.next = core::makeError(Error::Code::Unsupported, "/dev/kmsg unavailable");

    runtime::EventBus bus;
    runtime::TaskScheduler sched(1);
    app::DeviceService service(bus);
    pal::PlatformCapabilities caps{
        .deviceEnumeration = true, .privilegedChannel = true, .kernelLog = true};
    pal::BackendSet backends{.enumerator = pal,
                             .hotplug = pal::refusingHotplugMonitor(),
                             .controller = pal,
                             .drivers = pal,
                             .privileged = channel,
                             .systemInfo = pal::refusingSystemInfo(),
                             .criticality = pal::refusingCriticalityProber(),
                             .kernelLog = klog};
    app::ApplicationFacade facade(backends, caps, sched, bus, service);
    facade.refresh().wait();

    const auto r = facade.readDeviceLogsSync(d.id, KernelLogQuery{}, /*interactive=*/true);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().code, Error::Code::Unsupported);
    EXPECT_TRUE(channel.logCalls.empty());
}

TEST(DeviceLogVMTest, LoadsInitialAndIncrementalRefreshUsingNextSeq) {
    test::FakePal pal;
    test::FakePrivilegedChannel channel;
    StubKernelLog klog;
    core::Device d;
    d.id = core::DeviceId{"dev-1"};
    d.nativeId = "/sys/devices/pci0000:00/0000:00:14.0";
    pal.seedDevice(d);

    runtime::EventBus bus;
    runtime::TaskScheduler sched(1);
    app::DeviceService service(bus);
    pal::PlatformCapabilities caps{
        .deviceEnumeration = true, .privilegedChannel = true, .kernelLog = true};
    pal::BackendSet backends{.enumerator = pal,
                             .hotplug = pal::refusingHotplugMonitor(),
                             .controller = pal,
                             .drivers = pal,
                             .privileged = channel,
                             .systemInfo = pal::refusingSystemInfo(),
                             .criticality = pal::refusingCriticalityProber(),
                             .kernelLog = klog};
    app::ApplicationFacade facade(backends, caps, sched, bus, service);
    facade.refresh().wait();

    test::InlineUiDispatcher dispatcher;
    app::DeviceLogVM vm(facade, dispatcher);
    // Never loads at construction.
    EXPECT_EQ(klog.calls, 0);

    KernelLogReply first;
    first.records.push_back(makeRec(10, "initial-line"));
    first.meta.nextSeq = 10ULL;
    klog.next = first;

    vm.loadOrRefresh(d.id);
    vm.waitForIdle();

    ASSERT_EQ(vm.records().size(), 1U);
    EXPECT_EQ(vm.records()[0].text, "initial-line");
    EXPECT_TRUE(klog.lastQuery.fromStart);

    // Second loadOrRefresh on same device sends incremental query with afterSeq=10.
    KernelLogReply second;
    second.records.push_back(makeRec(11, "second-line"));
    second.meta.nextSeq = 11ULL;
    klog.next = second;

    vm.loadOrRefresh(d.id);
    vm.waitForIdle();

    EXPECT_FALSE(klog.lastQuery.fromStart);
    EXPECT_EQ(klog.lastQuery.afterSeq, 10ULL);
    ASSERT_EQ(vm.records().size(), 2U);
    EXPECT_EQ(vm.records()[1].text, "second-line");

    const auto lines = vm.displayLines();
    ASSERT_FALSE(lines.empty());
    EXPECT_EQ(lines.front(), core::kKernelLogScopeSentence);
}
