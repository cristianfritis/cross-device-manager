#include "devmgr/core/kernel_log.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace devmgr::core {
namespace {

std::optional<std::uint64_t> parseUint64(std::string_view s) {
    if (s.empty()) return std::nullopt;
    std::uint64_t v = 0;
    const char* begin = s.data();
    const char* end = begin + s.size();
    const auto [ptr, ec] = std::from_chars(begin, end, v);
    if (ec != std::errc{} || ptr != end) return std::nullopt;
    return v;
}

}  // namespace

std::optional<KernelLogRecord> parseKmsgRecord(std::string_view rawRecord) {
    if (rawRecord.empty()) return std::nullopt;

    const std::size_t firstNl = rawRecord.find('\n');
    std::string_view firstLine =
        firstNl == std::string_view::npos ? rawRecord : rawRecord.substr(0, firstNl);
    if (!firstLine.empty() && firstLine.back() == '\r') firstLine.remove_suffix(1);

    const std::size_t semi = firstLine.find(';');
    if (semi == std::string_view::npos) return std::nullopt;

    const std::string_view header = firstLine.substr(0, semi);
    const std::string_view message = firstLine.substr(semi + 1);

    // Header: <prio_and_fac>,<seq>,<timestamp_us>,<flags>[,<caller>]
    const std::size_t c1 = header.find(',');
    if (c1 == std::string_view::npos) return std::nullopt;
    const std::size_t c2 = header.find(',', c1 + 1);
    if (c2 == std::string_view::npos) return std::nullopt;
    const std::size_t c3 = header.find(',', c2 + 1);
    const std::string_view prioTok = header.substr(0, c1);
    const std::string_view seqTok = header.substr(c1 + 1, c2 - c1 - 1);
    const std::string_view tsTok =
        c3 == std::string_view::npos ? header.substr(c2 + 1) : header.substr(c2 + 1, c3 - c2 - 1);

    const auto rawPrio = parseUint64(prioTok);
    const auto seq = parseUint64(seqTok);
    const auto tsUs = parseUint64(tsTok);
    if (!rawPrio || !seq || !tsUs) return std::nullopt;

    KernelLogRecord rec;
    rec.priority = static_cast<std::uint32_t>(*rawPrio & 0x7ULL);
    rec.facility = static_cast<std::uint32_t>(*rawPrio >> 3ULL);
    rec.seq = *seq;
    rec.timestampUs = *tsUs;
    rec.text = std::string(message);

    // Parse optional continuation lines (" KEY=VALUE\n").
    if (firstNl != std::string_view::npos) {
        std::size_t pos = firstNl + 1;
        while (pos < rawRecord.size()) {
            const std::size_t nextNl = rawRecord.find('\n', pos);
            std::string_view line = nextNl == std::string_view::npos
                                        ? rawRecord.substr(pos)
                                        : rawRecord.substr(pos, nextNl - pos);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.starts_with(" DEVICE=")) {
                rec.deviceKey = std::string(line.substr(8));
            }
            if (nextNl == std::string_view::npos) break;
            pos = nextNl + 1;
        }
    }
    return rec;
}

KmsgScanAccumulator::KmsgScanAccumulator(const KernelLogQuery& query,
                                         const std::unordered_set<std::string>& deviceKeys)
    : query_(query),
      effectiveLimit_(std::clamp<std::uint32_t>(query.limit, 1U, kKernelLogMaxLimit)),
      deviceKeys_(deviceKeys) {}

void KmsgScanAccumulator::markPipeLost() {
    lost_ = true;
}

void KmsgScanAccumulator::feedRecord(const KernelLogRecord& record) {
    if (!sawAnyRecord_) {
        sawAnyRecord_ = true;
        firstAvailableSeq_ = record.seq;
        // Incremental loss check (Part A.4): overflow-safe even at UINT64_MAX.
        if (!query_.fromStart && firstAvailableSeq_ > query_.afterSeq &&
            (firstAvailableSeq_ - query_.afterSeq) > 1ULL) {
            lost_ = true;
        }
    }
    lastScannedSeq_ = record.seq;

    const bool matchesDevice = !record.deviceKey.empty() && deviceKeys_.contains(record.deviceKey);

    if (query_.fromStart) {
        if (!matchesDevice) return;
        if (kept_.size() == effectiveLimit_) {
            kept_.pop_front();
            truncated_ = true;
        }
        kept_.push_back(record);
        return;
    }

    // Incremental scan (fromStart == false): exclusive lower bound `seq > afterSeq`.
    if (record.seq <= query_.afterSeq) return;
    sawNewerRecord_ = true;
    if (incrementalStopped_) return;
    if (!matchesDevice) return;

    if (kept_.size() < effectiveLimit_) {
        kept_.push_back(record);
    } else {
        // One extra matching record remains: mark truncated and freeze the
        // cursor at the last returned record's seq so read-ahead never skips it.
        truncated_ = true;
        incrementalStopped_ = true;
        truncatedCursor_ = kept_.back().seq;
    }
}

KernelLogReply KmsgScanAccumulator::finish(bool keySetTruncated) {
    KernelLogReply reply;
    reply.records.assign(std::make_move_iterator(kept_.begin()),
                         std::make_move_iterator(kept_.end()));
    reply.meta.lost = lost_;
    reply.meta.truncated = truncated_;
    reply.meta.firstAvailableSeq = sawAnyRecord_ ? firstAvailableSeq_ : 0ULL;
    reply.meta.keySetTruncated = keySetTruncated;

    if (query_.fromStart) {
        // Omitted ONLY when the initial scan read zero records.
        if (sawAnyRecord_) reply.meta.nextSeq = lastScannedSeq_;
    } else if (incrementalStopped_) {
        reply.meta.nextSeq = truncatedCursor_;
    } else if (sawNewerRecord_) {
        reply.meta.nextSeq = lastScannedSeq_;
    } else {
        reply.meta.nextSeq = query_.afterSeq;
    }
    return reply;
}

const char* kernelLogPriorityLabel(std::uint32_t priority) {
    switch (priority & 0x7U) {
        case 0:
            return "emerg";
        case 1:
            return "alert";
        case 2:
            return "crit";
        case 3:
            return "err";
        case 4:
            return "warn";
        case 5:
            return "notice";
        case 6:
            return "info";
        case 7:
            return "debug";
        default:
            return "info";
    }
}

std::string formatKernelLogRecord(const KernelLogRecord& record) {
    const std::uint64_t secs = record.timestampUs / 1000000ULL;
    const std::uint64_t usecs = record.timestampUs % 1000000ULL;
    char prefix[64]{};
    std::snprintf(prefix, sizeof(prefix), "[%5llu.%06llu] [%-6s] ",
                  static_cast<unsigned long long>(secs), static_cast<unsigned long long>(usecs),
                  kernelLogPriorityLabel(record.priority));
    return std::string(prefix) + record.text;
}

std::string kernelLogReplyToJson(const KernelLogReply& reply) {
    nlohmann::ordered_json root;
    auto recs = nlohmann::ordered_json::array();
    for (const auto& r : reply.records) {
        recs.push_back(nlohmann::ordered_json{{"seq", r.seq},
                                              {"priority", r.priority},
                                              {"facility", r.facility},
                                              {"timestamp_us", r.timestampUs},
                                              {"text", r.text},
                                              {"device_key", r.deviceKey}});
    }
    root["records"] = std::move(recs);
    nlohmann::ordered_json meta;
    if (reply.meta.nextSeq.has_value()) meta["next_seq"] = *reply.meta.nextSeq;
    meta["lost"] = reply.meta.lost;
    meta["truncated"] = reply.meta.truncated;
    meta["first_available_seq"] = reply.meta.firstAvailableSeq;
    meta["key_set_truncated"] = reply.meta.keySetTruncated;
    root["meta"] = std::move(meta);
    return root.dump(2);
}

void appendKernelLogBuffer(std::vector<KernelLogRecord>& buffer,
                           const std::vector<KernelLogRecord>& incoming, bool& clientLimitHit,
                           std::size_t maxRecords) {
    if (incoming.empty() || maxRecords == 0) return;
    buffer.insert(buffer.end(), incoming.begin(), incoming.end());
    if (buffer.size() > maxRecords) {
        const std::size_t drop = buffer.size() - maxRecords;
        buffer.erase(
            buffer.begin(),
            buffer.begin() + static_cast<std::vector<KernelLogRecord>::difference_type>(drop));
        clientLimitHit = true;
    }
}

}  // namespace devmgr::core
