#include "tui/src/views/detail_pane.hpp"

#include <array>
#include <string>
#include <vector>

#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <gtest/gtest.h>

#include "devmgr/app/detail_document.hpp"
#include "devmgr/core/terminal_width.hpp"
#include "tui/src/theme.hpp"

namespace devmgr::tui {
namespace {

struct Size {
    int w;
    int h;
};
constexpr std::array<Size, 3> kSizes{{{120, 32}, {100, 28}, {80, 24}}};

ftxui::Screen renderTo(const ftxui::Element& el, Size s) {
    ftxui::Screen screen =
        ftxui::Screen::Create(ftxui::Dimension::Fixed(s.w), ftxui::Dimension::Fixed(s.h));
    ftxui::Render(screen, el);
    return screen;
}

std::string rowText(const ftxui::Screen& screen, int y) {
    std::string out;
    for (int x = 0; x < screen.dimx(); ++x) out += screen.PixelAt(x, y).character;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string allScreenText(const ftxui::Screen& screen) {
    std::string out;
    for (int y = 0; y < screen.dimy(); ++y) {
        out += rowText(screen, y);
        out.push_back('\n');
    }
    return out;
}

app::DetailDocument longDeviceDocument() {
    app::DetailDocument doc;
    doc.sections.push_back(app::DetailSection{
        .title = "Identity",
        .rows = {
            {.label = "Name",
             .value = "Fixture Extremely Long Device Name For Elision Testing Across Both "
                      "Surfaces 0123456789"},
            {.label = "Address", .value = "0000:c5:00.4", .monospace = true},
            {.label = "VID:PID", .value = "1022:15b8", .monospace = true},
            {.label = "Id", .value = "dev-abcdef0123456789abcdef0123456789", .monospace = true},
        }});
    doc.sections.push_back(app::DetailSection{
        .title = "Connection and properties",
        .rows = {
            {.label = "Identity",
             .value = "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3.1/1-3.1.4/1-3.1.4.2/"
                      "1-3.1.4.2.7",
             .monospace = true},
            {.label = "Parent device", .value = "Fixture Root Hub 日本語 Cafe\xCC\x81"},
        }});
    return doc;
}

TEST(DetailPaneRender, NarrowLayoutStacksLabelAboveWrappedValueWithoutCardBoxes) {
    const auto doc = longDeviceDocument();
    // 80x24 detail interior is ~32 columns (< 48 threshold).
    const auto lines = views::layoutDetailDocument(doc, 32);
    ASSERT_GT(lines.size(), 10U);

    // Every wrapped line respects the 31-column wrap budget (32 - 1 for scrollbar).
    std::string reassembled;
    for (const auto& l : lines) {
        const std::string full = l.labelPrefix + l.valueText;
        EXPECT_LE(core::displayWidth(full), 31U) << full;
        // Zero card-like sub-boxes inside the detail pane.
        EXPECT_EQ(full.find("╭"), std::string::npos);
        EXPECT_EQ(full.find("┌"), std::string::npos);
        reassembled += l.valueText;
    }
    // Complete 86-char name, deep path, and CJK/combining values survive without data loss.
    EXPECT_NE(reassembled.find("0123456789"), std::string::npos);
    EXPECT_NE(reassembled.find("1-3.1.4.2.7"), std::string::npos);
    EXPECT_NE(reassembled.find("日本語"), std::string::npos);
    EXPECT_NE(reassembled.find("Cafe\xCC\x81"), std::string::npos);

    // Stacked narrow format puts "Name:" on its own muted prefix line.
    bool sawStackedNameLabel = false;
    for (const auto& l : lines) {
        if (l.labelPrefix == "Name:" && l.valueText.empty()) sawStackedNameLabel = true;
    }
    EXPECT_TRUE(sawStackedNameLabel);
}

TEST(DetailPaneRender, WideLayoutUsesAlignedLabelsAndHangingIndent) {
    const auto doc = longDeviceDocument();
    const auto lines = views::layoutDetailDocument(doc, 72);
    bool sawAlignedName = false;
    bool sawHangingIndent = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].labelPrefix.starts_with("Name:") && !lines[i].valueText.empty()) {
            sawAlignedName = true;
            if (i + 1 < lines.size() && !lines[i + 1].labelPrefix.empty() &&
                lines[i + 1].labelPrefix.find_first_not_of(' ') == std::string::npos) {
                sawHangingIndent = true;
            }
        }
    }
    EXPECT_TRUE(sawAlignedName);
    EXPECT_TRUE(sawHangingIndent);
}

TEST(DetailPaneRender, ScrollingRecoversBottomFieldsAtEightyByTwentyFour) {
    const Theme theme(ColorMode::Full, false);
    const auto doc = longDeviceDocument();
    const Size paneSize{32, 12};
    const auto lines = views::layoutDetailDocument(doc, paneSize.w);
    const int total = static_cast<int>(lines.size());
    ASSERT_GT(total, paneSize.h);

    // Top viewport shows overflow cue and start of document.
    const auto topScreen = renderTo(views::renderDetailDocument(doc,
                                                                {.scrollOffset = 0,
                                                                 .focused = false,
                                                                 .interiorWidth = paneSize.w,
                                                                 .viewportHeight = paneSize.h},
                                                                theme),
                                    paneSize);
    const std::string topText = allScreenText(topScreen);
    EXPECT_NE(topText.find("Fixture Extremely Long"), std::string::npos) << topText;
    EXPECT_NE(topText.find("More:"), std::string::npos) << topText;

    // Scrolled to bottom with focus shows focused non-color cue and deep path tail.
    const auto bottomScreen = renderTo(views::renderDetailDocument(doc,
                                                                   {.scrollOffset = total,
                                                                    .focused = true,
                                                                    .interiorWidth = paneSize.w,
                                                                    .viewportHeight = paneSize.h},
                                                                   theme),
                                       paneSize);
    const std::string bottomText = allScreenText(bottomScreen);
    EXPECT_NE(bottomText.find("1-3.1.4.2.7"), std::string::npos) << bottomText;
    EXPECT_NE(bottomText.find("[Detail]"), std::string::npos) << bottomText;
    EXPECT_NE(bottomText.find("Esc: list"), std::string::npos) << bottomText;
    // Focus cue is inverted (non-color focus signal).
    EXPECT_TRUE(bottomScreen.PixelAt(0, paneSize.h - 1).inverted);
}

TEST(DetailPaneRender, EmptyDocumentRendersMutedPlaceholder) {
    const Theme theme(ColorMode::Full, false);
    const app::DetailDocument doc{.emptyMessage = "(no device selected)", .sections = {}};
    for (const Size s : kSizes) {
        const auto screen = renderTo(
            views::renderDetailDocument(
                doc,
                {.scrollOffset = 0, .focused = false, .interiorWidth = s.w, .viewportHeight = s.h},
                theme),
            s);
        EXPECT_NE(allScreenText(screen).find("(no device selected)"), std::string::npos)
            << "@" << s.w;
    }
}

TEST(DetailPaneRender, LegacyPlainModeElidesWithAsciiDots) {
    const Theme plain(ColorMode::Plain, false);
    const std::vector<std::string> lines{"Identity: " + std::string(200, 'x')};
    ftxui::Screen screen = renderTo(views::renderDetailPane(lines, plain), {80, 24});
    const std::string row = rowText(screen, 0);
    EXPECT_NE(row.find("..."), std::string::npos);
    for (const unsigned char c : row) EXPECT_LT(c, 0x80U) << row;
}

}  // namespace
}  // namespace devmgr::tui
