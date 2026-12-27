#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace devmgr::core {

// One decoded UTF-8 codepoint (or a single invalid byte mapped to U+FFFD).
struct DecodedCodepoint {
    char32_t codepoint = 0;
    std::size_t byteLength = 1;
    bool valid = true;
};

// One displayable unit: a base codepoint (or single invalid byte) together with
// any trailing zero-width combining marks that attach to it.
struct Utf8Cluster {
    std::string_view bytes;
    std::size_t width = 0;  // 0, 1, or 2 terminal cells
};

[[nodiscard]] DecodedCodepoint decodeUtf8At(std::string_view s, std::size_t offset);
[[nodiscard]] std::size_t codepointDisplayWidth(char32_t cp);
[[nodiscard]] std::vector<Utf8Cluster> splitDisplayClusters(std::string_view s);

// Exact terminal display width in columns (width-2 CJK, width-0 combining marks,
// width-1 ordinary glyphs and invalid UTF-8 bytes).
[[nodiscard]] std::size_t displayWidth(std::string_view s);

// Truncates `s` to fit within `maxCols` display columns, appending `ellipsis`
// only when truncation occurs. Never slices mid-codepoint, never detaches a
// combining mark from its base, and never places a width-2 glyph into 1 column.
[[nodiscard]] std::string truncateToWidth(std::string_view s, std::size_t maxCols,
                                          std::string_view ellipsis = "…");

// Truncates or right-pads `s` with spaces so the result fits `cols` columns
// (padded to exact `cols` width whenever `cols > 0` and `displayWidth(ellipsis) <= cols`).
[[nodiscard]] std::string padToWidth(std::string_view s, std::size_t cols,
                                     std::string_view ellipsis = "…");

// Wraps `s` into lines of at most `maxCols` display columns each, preserving
// explicit newlines and breaking long tokens cleanly on display-cluster
// boundaries without dropping characters or entering an infinite loop.
[[nodiscard]] std::vector<std::string> wrapToWidth(std::string_view s, std::size_t maxCols);

}  // namespace devmgr::core
