#include "devmgr/core/terminal_width.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace devmgr::core {
namespace {

struct CodepointRange {
    char32_t first;
    char32_t last;
};

constexpr char32_t kReplacementChar = U'\uFFFD';
constexpr unsigned char kContMask = 0xC0U;
constexpr unsigned char kContBits = 0x80U;
constexpr unsigned char kAsciiLimit = 0x80U;
constexpr unsigned char kTwoByteMin = 0xC2U;
constexpr unsigned char kTwoByteMax = 0xDFU;
constexpr unsigned char kThreeByteMin = 0xE0U;
constexpr unsigned char kThreeByteMax = 0xEFU;
constexpr unsigned char kFourByteMin = 0xF0U;
constexpr unsigned char kFourByteMax = 0xF4U;
constexpr unsigned char kPayload6Mask = 0x3FU;
constexpr unsigned char kPayload5Mask = 0x1FU;
constexpr unsigned char kPayload4Mask = 0x0FU;
constexpr unsigned char kPayload3Mask = 0x07U;
constexpr unsigned int kShift6 = 6U;
constexpr unsigned int kShift12 = 12U;
constexpr unsigned int kShift18 = 18U;
constexpr char32_t kMinThreeByteCp = 0x0800U;
constexpr char32_t kMinFourByteCp = 0x10000U;
constexpr char32_t kMaxUnicodeCp = 0x10FFFFU;
constexpr char32_t kSurrogateFirst = 0xD800U;
constexpr char32_t kSurrogateLast = 0xDFFFU;
constexpr char32_t kC0Limit = 0x20U;
constexpr char32_t kDelCp = 0x7FU;
constexpr char32_t kC1Last = 0x9FU;

bool isCont(unsigned char byte) {
    return (byte & kContMask) == kContBits;
}

bool inSortedRanges(char32_t cp, std::span<const CodepointRange> ranges) {
    const auto it = std::ranges::lower_bound(ranges, cp, {}, &CodepointRange::last);
    return it != ranges.end() && cp >= it->first;
}

bool isZeroWidth(char32_t cp) {
    if (cp < kC0Limit || (cp >= kDelCp && cp <= kC1Last)) return true;
    static constexpr std::array<CodepointRange, 32> kCombining = {{
        {.first = 0x0300U, .last = 0x036FU}, {.first = 0x0483U, .last = 0x0489U},
        {.first = 0x0591U, .last = 0x05BDU}, {.first = 0x05BFU, .last = 0x05BFU},
        {.first = 0x05C1U, .last = 0x05C2U}, {.first = 0x05C4U, .last = 0x05C5U},
        {.first = 0x05C7U, .last = 0x05C7U}, {.first = 0x0610U, .last = 0x061AU},
        {.first = 0x064BU, .last = 0x065FU}, {.first = 0x0670U, .last = 0x0670U},
        {.first = 0x06D6U, .last = 0x06DCU}, {.first = 0x06DFU, .last = 0x06E4U},
        {.first = 0x06E7U, .last = 0x06E8U}, {.first = 0x06EAU, .last = 0x06EDU},
        {.first = 0x0711U, .last = 0x0711U}, {.first = 0x0730U, .last = 0x074AU},
        {.first = 0x07A6U, .last = 0x07B0U}, {.first = 0x07EBU, .last = 0x07F3U},
        {.first = 0x0901U, .last = 0x0902U}, {.first = 0x093CU, .last = 0x093CU},
        {.first = 0x0941U, .last = 0x0948U}, {.first = 0x094DU, .last = 0x094DU},
        {.first = 0x1AB0U, .last = 0x1AFFU}, {.first = 0x1DC0U, .last = 0x1DFFU},
        {.first = 0x200BU, .last = 0x200FU}, {.first = 0x202AU, .last = 0x202EU},
        {.first = 0x2060U, .last = 0x2064U}, {.first = 0x20D0U, .last = 0x20FFU},
        {.first = 0xFE00U, .last = 0xFE0FU}, {.first = 0xFE20U, .last = 0xFE2FU},
        {.first = 0xFEFFU, .last = 0xFEFFU}, {.first = 0xE0100U, .last = 0xE01EFU},
    }};
    return inSortedRanges(cp, kCombining);
}

bool isDoubleWidth(char32_t cp) {
    static constexpr std::array<CodepointRange, 13> kWide = {{
        {.first = 0x1100U, .last = 0x115FU},
        {.first = 0x2329U, .last = 0x232AU},
        {.first = 0x2E80U, .last = 0x303EU},
        {.first = 0x3040U, .last = 0xA4CFU},
        {.first = 0xAC00U, .last = 0xD7A3U},
        {.first = 0xF900U, .last = 0xFAFFU},
        {.first = 0xFE10U, .last = 0xFE19U},
        {.first = 0xFE30U, .last = 0xFE6FU},
        {.first = 0xFF00U, .last = 0xFF60U},
        {.first = 0xFFE0U, .last = 0xFFE6U},
        {.first = 0x1F300U, .last = 0x1FAFFU},
        {.first = 0x20000U, .last = 0x2FFFDU},
        {.first = 0x30000U, .last = 0x3FFFDU},
    }};
    return inSortedRanges(cp, kWide);
}

DecodedCodepoint invalidByte() {
    return {.codepoint = kReplacementChar, .byteLength = 1, .valid = false};
}

DecodedCodepoint decodeTwoByte(std::string_view tail) {
    if (tail.size() < 2) return invalidByte();
    const auto b0 = static_cast<unsigned char>(tail[0]);
    const auto b1 = static_cast<unsigned char>(tail[1]);
    if (!isCont(b1)) return invalidByte();
    const char32_t cp = (static_cast<char32_t>(b0 & kPayload5Mask) << kShift6) |
                        static_cast<char32_t>(b1 & kPayload6Mask);
    return {.codepoint = cp, .byteLength = 2, .valid = true};
}

DecodedCodepoint decodeThreeByte(std::string_view tail) {
    if (tail.size() < 3) return invalidByte();
    const auto b0 = static_cast<unsigned char>(tail[0]);
    const auto b1 = static_cast<unsigned char>(tail[1]);
    const auto b2 = static_cast<unsigned char>(tail[2]);
    if (!isCont(b1) || !isCont(b2)) return invalidByte();
    const char32_t cp = (static_cast<char32_t>(b0 & kPayload4Mask) << kShift12) |
                        (static_cast<char32_t>(b1 & kPayload6Mask) << kShift6) |
                        static_cast<char32_t>(b2 & kPayload6Mask);
    if (cp < kMinThreeByteCp || (cp >= kSurrogateFirst && cp <= kSurrogateLast)) {
        return invalidByte();
    }
    return {.codepoint = cp, .byteLength = 3, .valid = true};
}

DecodedCodepoint decodeFourByte(std::string_view tail) {
    if (tail.size() < 4) return invalidByte();
    const auto b0 = static_cast<unsigned char>(tail[0]);
    const auto b1 = static_cast<unsigned char>(tail[1]);
    const auto b2 = static_cast<unsigned char>(tail[2]);
    const auto b3 = static_cast<unsigned char>(tail[3]);
    if (!isCont(b1) || !isCont(b2) || !isCont(b3)) return invalidByte();
    const char32_t cp = (static_cast<char32_t>(b0 & kPayload3Mask) << kShift18) |
                        (static_cast<char32_t>(b1 & kPayload6Mask) << kShift12) |
                        (static_cast<char32_t>(b2 & kPayload6Mask) << kShift6) |
                        static_cast<char32_t>(b3 & kPayload6Mask);
    if (cp < kMinFourByteCp || cp > kMaxUnicodeCp) return invalidByte();
    return {.codepoint = cp, .byteLength = 4, .valid = true};
}

std::string takePrefixClusters(const std::vector<Utf8Cluster>& clusters, std::size_t maxCols) {
    std::string out;
    std::size_t used = 0;
    for (const auto& c : clusters) {
        if (used + c.width > maxCols) break;
        out.append(c.bytes);
        used += c.width;
    }
    return out;
}

bool isWhitespaceCluster(const Utf8Cluster& c) {
    return c.bytes == " " || c.bytes == "\t";
}

struct WrapSpan {
    std::size_t end = 0;
    std::size_t nextPos = 0;
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
WrapSpan nextWrapSpan(const std::vector<Utf8Cluster>& clusters, std::size_t pos,
                      std::size_t maxCols) {
    std::size_t width = 0;
    std::size_t end = pos;
    std::size_t lastSpace = clusters.size();
    while (end < clusters.size()) {
        const std::size_t nextW = width + clusters[end].width;
        if (nextW > maxCols && end > pos) break;
        if (isWhitespaceCluster(clusters[end])) lastSpace = end;
        width = nextW;
        ++end;
        if (width >= maxCols && end > pos) break;
    }
    if (end < clusters.size() && lastSpace > pos && lastSpace < end) {
        std::size_t nextPos = lastSpace + 1;
        while (nextPos < clusters.size() && isWhitespaceCluster(clusters[nextPos])) ++nextPos;
        return {.end = lastSpace, .nextPos = nextPos};
    }
    return {.end = end, .nextPos = end};
}

void wrapParagraph(std::string_view line, std::size_t maxCols, std::vector<std::string>& out) {
    const auto clusters = splitDisplayClusters(line);
    if (clusters.empty()) {
        out.emplace_back();
        return;
    }
    std::size_t pos = 0;
    while (pos < clusters.size()) {
        const WrapSpan span = nextWrapSpan(clusters, pos, maxCols);
        std::string segment;
        for (std::size_t i = pos; i < span.end; ++i) segment.append(clusters[i].bytes);
        out.push_back(std::move(segment));
        pos = span.nextPos;
    }
}

}  // namespace

DecodedCodepoint decodeUtf8At(std::string_view s, std::size_t offset) {
    if (offset >= s.size()) return {.codepoint = 0, .byteLength = 0, .valid = false};
    const std::string_view tail = s.substr(offset);
    const auto lead = static_cast<unsigned char>(tail[0]);
    if (lead < kAsciiLimit) {
        return {.codepoint = static_cast<char32_t>(lead), .byteLength = 1, .valid = true};
    }
    if (lead >= kTwoByteMin && lead <= kTwoByteMax) return decodeTwoByte(tail);
    if (lead >= kThreeByteMin && lead <= kThreeByteMax) return decodeThreeByte(tail);
    if (lead >= kFourByteMin && lead <= kFourByteMax) return decodeFourByte(tail);
    return invalidByte();
}

std::size_t codepointDisplayWidth(char32_t cp) {
    if (isZeroWidth(cp)) return 0;
    if (isDoubleWidth(cp)) return 2;
    return 1;
}

std::vector<Utf8Cluster> splitDisplayClusters(std::string_view s) {
    std::vector<Utf8Cluster> clusters;
    std::size_t offset = 0;
    while (offset < s.size()) {
        const DecodedCodepoint d = decodeUtf8At(s, offset);
        const std::size_t w = d.valid ? codepointDisplayWidth(d.codepoint) : 1;
        if (w == 0 && !clusters.empty() && d.codepoint >= kC0Limit && d.codepoint != kDelCp &&
            d.codepoint > kC1Last) {
            auto& prev = clusters.back();
            const auto start = static_cast<std::size_t>(prev.bytes.data() - s.data());
            prev.bytes = s.substr(start, (offset - start) + d.byteLength);
        } else {
            clusters.push_back(Utf8Cluster{.bytes = s.substr(offset, d.byteLength), .width = w});
        }
        offset += d.byteLength;
    }
    return clusters;
}

std::size_t displayWidth(std::string_view s) {
    std::size_t total = 0;
    std::size_t offset = 0;
    while (offset < s.size()) {
        const DecodedCodepoint d = decodeUtf8At(s, offset);
        total += d.valid ? codepointDisplayWidth(d.codepoint) : 1;
        offset += d.byteLength;
    }
    return total;
}

std::string truncateToWidth(std::string_view s, std::size_t maxCols, std::string_view ellipsis) {
    if (maxCols == 0) return {};
    if (displayWidth(s) <= maxCols) return std::string(s);
    const std::size_t ellW = displayWidth(ellipsis);
    if (ellW >= maxCols) return takePrefixClusters(splitDisplayClusters(ellipsis), maxCols);
    std::string out = takePrefixClusters(splitDisplayClusters(s), maxCols - ellW);
    out.append(ellipsis);
    return out;
}

std::string padToWidth(std::string_view s, std::size_t cols, std::string_view ellipsis) {
    if (cols == 0) return {};
    std::string out = truncateToWidth(s, cols, ellipsis);
    const std::size_t w = displayWidth(out);
    if (w < cols) out.append(cols - w, ' ');
    return out;
}

std::vector<std::string> wrapToWidth(std::string_view s, std::size_t maxCols) {
    const std::size_t limit = std::max<std::size_t>(1, maxCols);
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t nl = s.find('\n', start);
        const std::size_t end = nl == std::string_view::npos ? s.size() : nl;
        std::string_view line = s.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        wrapParagraph(line, limit, out);
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return out;
}

}  // namespace devmgr::core
