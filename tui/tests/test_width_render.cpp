#include <array>
#include <string>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <gtest/gtest.h>

#include "devmgr/core/terminal_width.hpp"
#include "tui/src/render_util.hpp"
#include "tui/src/theme.hpp"
#include "tui/src/views/devices_view.hpp"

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

TEST(WidthRender, CjkCombiningAndInvalidUtf8NeverCorruptPaneBorders) {
    const Theme theme(ColorCapability::Ansi16, GlyphCapability::Unicode);
    const std::string cjkRow = "日本語の長いデバイス名テスト表示幅チェック用の文字列0123456789";
    const std::string combiningRow =
        std::string("Cafe\xCC\x81 Re\xCC\x81seau Controller ") + std::string(40, 'x');
    const std::string invalidUtf8Row =
        std::string("BadUTF8 ") + "\x80\xE2\x82\xC0\xAF" + std::string(50, 'z');

    for (const Size s : kSizes) {
        const auto el = views::renderDevicesView(
            {.activeTab = 0,
             .filterInput = ftxui::text("filter"),
             .deviceList = ftxui::vbox({
                 views::renderDeviceRow(cjkRow, true, true, render::Glyph::Enabled, Role::Nominal,
                                        theme),
                 views::renderDeviceRow(combiningRow, false, true, render::Glyph::Enabled,
                                        Role::Nominal, theme),
                 views::renderDeviceRow(invalidUtf8Row, false, true, render::Glyph::Disabled,
                                        Role::Muted, theme),
             }),
             .detail = ftxui::vbox({render::elidedText("Name: " + cjkRow, theme)}),
             .statusText = "Ready",
             .leftPaneWidth = 44,
             .terminalWidth = s.w,
             .viewLabel = "Bus"},
            theme);

        const ftxui::Screen screen = renderTo(el, s);
        for (int y = 0; y < screen.dimy(); ++y) {
            const std::string row = rowText(screen, y);
            EXPECT_LE(core::displayWidth(row), static_cast<std::size_t>(s.w))
                << "@" << s.w << "x" << s.h << " row " << y << ": " << row;
        }
        // Rightmost border of the detail pane stays intact on the list rows
        // (below filter sep y=5 and above the bottom border at y=s.h-3, marker
        // legend at y=s.h-2, and status bar at y=s.h-1).
        for (int y = 6; y < s.h - 3; ++y) {
            EXPECT_EQ(screen.PixelAt(0, y).character, "│") << "@" << s.w << " y=" << y;
            EXPECT_EQ(screen.PixelAt(45, y).character, "│") << "@" << s.w << " y=" << y;
            EXPECT_EQ(screen.PixelAt(s.w - 1, y).character, "│") << "@" << s.w << " y=" << y;
        }
        EXPECT_NE(rowText(screen, s.h - 2).find("Markers:"), std::string::npos)
            << "@" << s.w << "x" << s.h;
    }
}

}  // namespace
}  // namespace devmgr::tui
