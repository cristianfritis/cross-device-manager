#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace devmgr::core {

// Shared read-only device kernel log model, /dev/kmsg parser, and cursor
// accumulator (S06 / diag-kmsg, Part A.3 / A.4 / A.6).

inline constexpr std::uint32_t kKernelLogDefaultLimit = 200;
inline constexpr std::uint32_t kKernelLogMaxLimit = 1000;
inline constexpr std::size_t kKernelLogClientBufferLimit = 5000;

inline constexpr const char* kKernelLogScopeSentence =
    "Shows kernel messages tagged with this device or its child nodes that are still in the "
    "kernel buffer. Messages without a device tag, and most block-layer I/O errors, are not "
    "included.";

inline constexpr const char* kKernelLogClientCapNote =
    "Older records not shown: display limit of 5000 reached.";

struct KernelLogRecord {
    std::uint64_t seq = 0;
    std::uint32_t priority = 0;  // syslog level 0..7
    std::uint32_t facility = 0;  // syslog facility
    std::uint64_t timestampUs = 0;
    std::string text;
    std::string deviceKey;

    friend bool operator==(const KernelLogRecord&, const KernelLogRecord&) = default;
};

struct KernelLogQuery {
    std::uint64_t afterSeq = 0;  // exclusive lower bound; ignored when fromStart == true
    bool fromStart = true;
    std::uint32_t limit = kKernelLogDefaultLimit;  // 1..1000 (0 is InvalidArgs)

    friend bool operator==(const KernelLogQuery&, const KernelLogQuery&) = default;
};

struct KernelLogMeta {
    // Omitted ONLY when an initial (fromStart=true) scan read zero records.
    std::optional<std::uint64_t> nextSeq;
    bool lost = false;
    bool truncated = false;
    std::uint64_t firstAvailableSeq = 0;
    bool keySetTruncated = false;

    friend bool operator==(const KernelLogMeta&, const KernelLogMeta&) = default;
};

struct KernelLogReply {
    std::vector<KernelLogRecord> records;
    KernelLogMeta meta;

    friend bool operator==(const KernelLogReply&, const KernelLogReply&) = default;
};

// Parses one raw /dev/kmsg read buffer:
//   "<prio_and_fac>,<seq>,<timestamp_us>,<flags>;<text>\n[ SUBSYSTEM=...\n][ DEVICE=...\n]"
// Returns nullopt on malformed header lines.
std::optional<KernelLogRecord> parseKmsgRecord(std::string_view rawRecord);

// Pure A.4 cursor accumulator shared by direct /dev/kmsg reads, devmgrd, and
// unit-test fixtures.
class KmsgScanAccumulator {
   public:
    KmsgScanAccumulator(const KernelLogQuery& query,
                        const std::unordered_set<std::string>& deviceKeys);

    // Call when /dev/kmsg read() returns EPIPE (ring buffer wrapped mid-scan).
    void markPipeLost();

    // Feed one parsed record in scan order (oldest to newest).
    void feedRecord(const KernelLogRecord& record);

    // Finalize the reply according to Part A.4 cursor rules.
    [[nodiscard]] KernelLogReply finish(bool keySetTruncated = false);

   private:
    KernelLogQuery query_;
    std::uint32_t effectiveLimit_ = 1;
    const std::unordered_set<std::string>& deviceKeys_;

    bool sawAnyRecord_ = false;
    bool sawNewerRecord_ = false;
    std::uint64_t firstAvailableSeq_ = 0;
    std::uint64_t lastScannedSeq_ = 0;
    bool lost_ = false;
    bool truncated_ = false;
    bool incrementalStopped_ = false;
    std::uint64_t truncatedCursor_ = 0;
    std::deque<KernelLogRecord> kept_;
};

// Syslog level 0..7 short tag ("emerg", "alert", "crit", "err", "warn",
// "notice", "info", "debug").
const char* kernelLogPriorityLabel(std::uint32_t priority);

// Human-readable single-line rendering shared by GUI, TUI, and CLI:
// "[   12.345678] [warn] message text"
std::string formatKernelLogRecord(const KernelLogRecord& record);

// Stable JSON serialization for `devmgr devices log <id> --json`.
std::string kernelLogReplyToJson(const KernelLogReply& reply);

// Appends incoming records into the client display buffer, enforcing the
// 5000-record cap by dropping oldest entries and setting `clientLimitHit`
// (strictly separate from kernel `meta.lost`).
void appendKernelLogBuffer(std::vector<KernelLogRecord>& buffer,
                           const std::vector<KernelLogRecord>& incoming, bool& clientLimitHit,
                           std::size_t maxRecords = kKernelLogClientBufferLimit);

}  // namespace devmgr::core
