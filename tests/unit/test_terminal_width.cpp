#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "devmgr/core/terminal_width.hpp"

using namespace devmgr::core;

TEST(TerminalWidth, AsciiAndMultiByteSingleWidth) {
    EXPECT_EQ(displayWidth(""), 0U);
    EXPECT_EQ(displayWidth("hello"), 5U);
    EXPECT_EQ(displayWidth("…"), 1U);
    EXPECT_EQ(displayWidth("—"), 1U);
    EXPECT_EQ(displayWidth("·"), 1U);
    EXPECT_EQ(displayWidth("café"), 4U);  // precomposed U+00E9
}

TEST(TerminalWidth, CjkFullwidthCharactersCountAsTwoCells) {
    // 3 CJK characters = 6 columns (9 UTF-8 bytes).
    EXPECT_EQ(displayWidth("日本語"), 6U);
    EXPECT_EQ(displayWidth("AB中CD"), 6U);
    // Odd remaining column: never place a width-2 glyph into 1 remaining cell.
    // maxCols = 4, ellipsis "…" (1 col) => budget 3 cols => "日" (2 cols) + "…" (1 col) = 3 cols.
    const std::string trunc = truncateToWidth("日本語", 4, "…");
    EXPECT_EQ(trunc, "日…");
    EXPECT_LE(displayWidth(trunc), 4U);

    // padToWidth fills the 1-cell remainder so column alignment stays exact.
    const std::string padded = padToWidth("日本語", 4, "…");
    EXPECT_EQ(padded, "日… ");
    EXPECT_EQ(displayWidth(padded), 4U);
}

TEST(TerminalWidth, CombiningDiacriticsHaveZeroWidthAndStayAttached) {
    // 'e' + U+0301 COMBINING ACUTE ACCENT = 1 column, 3 bytes.
    const std::string decomposed = "cafe\xCC\x81";
    EXPECT_EQ(displayWidth(decomposed), 4U);
    const auto clusters = splitDisplayClusters(decomposed);
    ASSERT_EQ(clusters.size(), 4U);
    EXPECT_EQ(clusters[3].bytes, "e\xCC\x81");
    EXPECT_EQ(clusters[3].width, 1U);

    // Truncating after the accented 'e' keeps the combining mark attached.
    EXPECT_EQ(truncateToWidth(decomposed + "XYZ", 5, "…"), decomposed + "…");
    EXPECT_EQ(displayWidth(truncateToWidth(decomposed + "XYZ", 5, "…")), 5U);
}

TEST(TerminalWidth, InvalidUtf8NeverLoopsOrSlicesMidCodepoint) {
    // Stray continuation byte, truncated 3-byte sequence, overlong 2-byte sequence.
    const std::string malformed = std::string("a") + "\x80" + "\xE2\x82" + "\xC0\xAF" + "b";
    EXPECT_EQ(displayWidth(malformed), 7U);
    const std::string trunc = truncateToWidth(malformed, 4, "...");
    EXPECT_LE(displayWidth(trunc), 4U);
    EXPECT_EQ(trunc, "a...");
    const std::string padded = padToWidth(malformed, 5, "...");
    EXPECT_EQ(displayWidth(padded), 5U);
}

TEST(TerminalWidth, TruncateRespectsAsciiAndNarrowEllipsisBudgets) {
    EXPECT_EQ(truncateToWidth("abcdef", 6, "..."), "abcdef");
    EXPECT_EQ(truncateToWidth("abcdefg", 6, "..."), "abc...");
    EXPECT_EQ(truncateToWidth("abcdefg", 2, "..."), "..");
    EXPECT_EQ(truncateToWidth("abcdefg", 0, "..."), "");
}

TEST(TerminalWidth, WrapToWidthPreservesAllCharactersAndRespectsColumnBudget) {
    const std::string deepPath =
        "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3.1/1-3.1.4/1-3.1.4.2/1-3.1.4.2.7";
    const auto wrapped = wrapToWidth(deepPath, 24);
    ASSERT_GT(wrapped.size(), 1U);
    std::string reassembled;
    for (const auto& line : wrapped) {
        EXPECT_LE(displayWidth(line), 24U) << line;
        reassembled += line;
    }
    EXPECT_EQ(reassembled, deepPath);

    // CJK wrapping never exceeds the budget and never loops even at width 1.
    const auto cjkWrapped = wrapToWidth("日本語テスト", 5);
    std::string cjkReassembled;
    for (const auto& line : cjkWrapped) {
        EXPECT_LE(displayWidth(line), 5U) << line;
        cjkReassembled += line;
    }
    EXPECT_EQ(cjkReassembled, "日本語テスト");

    // Defensive width=1 with width-2 glyph: still terminates and preserves characters.
    const auto narrow = wrapToWidth("日本", 1);
    ASSERT_EQ(narrow.size(), 2U);
    EXPECT_EQ(narrow[0], "日");
    EXPECT_EQ(narrow[1], "本");
}
