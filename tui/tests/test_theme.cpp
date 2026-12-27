// Render & unit tests for the orthogonal TUI Theme capability matrix
// (docs/DESIGN.md §4.1, §8, §12.1; tui-presentation spec).
#include "tui/src/theme.hpp"

#include <array>
#include <cstdlib>
#include <string>
#include <string_view>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>

#include <gtest/gtest.h>

#include "devmgr/core/terminal_width.hpp"
#include "tui/src/render_util.hpp"
#include "tui/src/views/devices_view.hpp"
#include "tui/src/views/modules_view.hpp"
#include "tui/src/views/snapshots_view.hpp"
#include "tui/src/views/updates_view.hpp"

namespace devmgr::tui {
namespace {

using ftxui::Color;

ftxui::Pixel renderRole(const Theme& theme, Role role) {
    ftxui::Screen screen =
        ftxui::Screen::Create(ftxui::Dimension::Fixed(1), ftxui::Dimension::Fixed(1));
    ftxui::Element el = ftxui::text("x") | theme.decorate(role);
    ftxui::Render(screen, el);
    return screen.PixelAt(0, 0);
}

bool screenIsAscii(const ftxui::Screen& screen) {
    for (int y = 0; y < screen.dimy(); ++y) {
        for (int x = 0; x < screen.dimx(); ++x) {
            for (unsigned char c : screen.PixelAt(x, y).character) {
                if (c > 0x7FU) return false;
            }
        }
    }
    return true;
}

std::string screenText(const ftxui::Screen& screen) {
    std::string out;
    for (int y = 0; y < screen.dimy(); ++y) {
        for (int x = 0; x < screen.dimx(); ++x) out += screen.PixelAt(x, y).character;
        out.push_back('\n');
    }
    return out;
}

TerminalEnv allowlistedKittyEnv() {
    TerminalEnv env;
    env.isTty = true;
    env.term = "xterm-kitty";
    env.lang = "en_US.UTF-8";
    return env;
}

// -------------------------------------------------------------------------
// 3.1 Pure orthogonal ColorCapability x GlyphCapability decision matrix.
// -------------------------------------------------------------------------

TEST(ThemeClassify, AllowlistedGraphicalUtf8TerminalDefaultsToAnsi16Unicode) {
    const auto res = Theme::classify(allowlistedKittyEnv(), {});
    EXPECT_EQ(res.color, ColorCapability::Ansi16);
    EXPECT_EQ(res.glyphs, GlyphCapability::Unicode);
    EXPECT_FALSE(res.reason.empty());

    TerminalEnv konsole;
    konsole.isTty = true;
    konsole.term = "xterm-256color";
    konsole.lang = "C.UTF-8";
    konsole.hasGraphicalHint = true;
    const auto kres = Theme::classify(konsole, {});
    EXPECT_EQ(kres.color, ColorCapability::Ansi16);
    EXPECT_EQ(kres.glyphs, GlyphCapability::Unicode);

    TerminalEnv iterm;
    iterm.isTty = true;
    iterm.term = "xterm-256color";
    iterm.lcCtype = "en_US.utf8";
    iterm.termProgram = "iTerm.app";
    const auto ires = Theme::classify(iterm, {});
    EXPECT_EQ(ires.color, ColorCapability::Ansi16);
    EXPECT_EQ(ires.glyphs, GlyphCapability::Unicode);
}

TEST(ThemeClassify, NoColorDisablesColorOnlyWithoutAlteringGlyphTier) {
    // Allowlisted Unicode terminal + NO_COLOR -> None + Unicode.
    TerminalEnv kittyNoColor = allowlistedKittyEnv();
    kittyNoColor.noColor = true;
    const auto resEnv = Theme::classify(kittyNoColor, {});
    EXPECT_EQ(resEnv.color, ColorCapability::None);
    EXPECT_EQ(resEnv.glyphs, GlyphCapability::Unicode);

    // Allowlisted Unicode terminal + --no-color -> None + Unicode.
    const auto resFlag = Theme::classify(allowlistedKittyEnv(), {.noColor = true});
    EXPECT_EQ(resFlag.color, ColorCapability::None);
    EXPECT_EQ(resFlag.glyphs, GlyphCapability::Unicode);

    // Unverified ASCII terminal + NO_COLOR -> None + Ascii.
    TerminalEnv unknown;
    unknown.isTty = true;
    unknown.term = "vt100";
    unknown.lang = "C.UTF-8";
    unknown.noColor = true;
    const auto resAscii = Theme::classify(unknown, {});
    EXPECT_EQ(resAscii.color, ColorCapability::None);
    EXPECT_EQ(resAscii.glyphs, GlyphCapability::Ascii);
}

TEST(ThemeClassify, TermLinuxResolvesAnsi16PlusAsciiAndRejectsUnicodeOptIn) {
    TerminalEnv console;
    console.isTty = true;
    console.term = "linux";
    console.lang = "en_US.UTF-8";

    const auto res = Theme::classify(console, {});
    EXPECT_EQ(res.color, ColorCapability::Ansi16);
    EXPECT_EQ(res.glyphs, GlyphCapability::Ascii);

    // Even explicit --unicode cannot force Unicode on TERM=linux.
    const auto resUni = Theme::classify(console, {.unicode = true});
    EXPECT_EQ(resUni.color, ColorCapability::Ansi16);
    EXPECT_EQ(resUni.glyphs, GlyphCapability::Ascii);

    // NO_COLOR still disables color on TERM=linux.
    console.noColor = true;
    const auto resNoColor = Theme::classify(console, {});
    EXPECT_EQ(resNoColor.color, ColorCapability::None);
    EXPECT_EQ(resNoColor.glyphs, GlyphCapability::Ascii);
}

TEST(ThemeClassify, TermDumbAndAsciiFlagAlwaysForceNoneAndAscii) {
    TerminalEnv dumb = allowlistedKittyEnv();
    dumb.term = "dumb";
    const auto dumbRes = Theme::classify(dumb, {.unicode = true});
    EXPECT_EQ(dumbRes.color, ColorCapability::None);
    EXPECT_EQ(dumbRes.glyphs, GlyphCapability::Ascii);

    // --ascii overrides everything, including allowlisted terminal and --unicode.
    const auto asciiRes =
        Theme::classify(allowlistedKittyEnv(), {.noColor = false, .ascii = true, .unicode = true});
    EXPECT_EQ(asciiRes.color, ColorCapability::None);
    EXPECT_EQ(asciiRes.glyphs, GlyphCapability::Ascii);
}

TEST(ThemeClassify, UnknownNonUtf8NonTtySshTmuxScreenDefaultToAscii) {
    // Non-UTF-8 locale (LC_ALL overrides LANG).
    TerminalEnv cLocale = allowlistedKittyEnv();
    cLocale.lcAll = "C";
    EXPECT_EQ(Theme::classify(cLocale, {}).glyphs, GlyphCapability::Ascii);
    // --unicode never overrides non-UTF-8 locale.
    EXPECT_EQ(Theme::classify(cLocale, {.unicode = true}).glyphs, GlyphCapability::Ascii);

    // Non-interactive stdout (not a TTY).
    TerminalEnv nonTty = allowlistedKittyEnv();
    nonTty.isTty = false;
    EXPECT_EQ(Theme::classify(nonTty, {}).glyphs, GlyphCapability::Ascii);

    // SSH, tmux, and screen do not prove font support by default.
    TerminalEnv sshEnv = allowlistedKittyEnv();
    sshEnv.hasSsh = true;
    TerminalEnv tmuxEnv = allowlistedKittyEnv();
    tmuxEnv.hasTmux = true;
    tmuxEnv.term = "tmux-256color";
    TerminalEnv screenEnv = allowlistedKittyEnv();
    screenEnv.hasScreen = true;
    screenEnv.term = "screen-256color";
    TerminalEnv bareXterm;
    bareXterm.isTty = true;
    bareXterm.term = "xterm-256color";
    bareXterm.lang = "en_US.UTF-8";

    for (const TerminalEnv& env : {sshEnv, tmuxEnv, screenEnv, bareXterm}) {
        EXPECT_EQ(Theme::classify(env, {}).glyphs, GlyphCapability::Ascii);
        EXPECT_EQ(Theme::classify(env, {}).color, ColorCapability::Ansi16);
        // Explicit --unicode opts in cleanly because locale is UTF-8 and TERM is compatible.
        EXPECT_EQ(Theme::classify(env, {.unicode = true}).glyphs, GlyphCapability::Unicode);
    }
}

// -------------------------------------------------------------------------
// Role decoration & color independence.
// -------------------------------------------------------------------------

TEST(ThemeDecorate, Ansi16MapsRolesToAnsiColoursAndNoneIsIdentity) {
    const Theme colored(ColorCapability::Ansi16, GlyphCapability::Unicode);
    EXPECT_EQ(renderRole(colored, Role::Accent).foreground_color, Color::Cyan);
    // Nominal uses the terminal's default foreground at full contrast (never
    // dim green, which lowered readability and implied "verified healthy").
    EXPECT_EQ(renderRole(colored, Role::Nominal).foreground_color, Color::Default);
    EXPECT_FALSE(renderRole(colored, Role::Nominal).dim);
    EXPECT_EQ(renderRole(colored, Role::Success).foreground_color, Color::Green);
    EXPECT_FALSE(renderRole(colored, Role::Success).dim);
    EXPECT_EQ(renderRole(colored, Role::Warning).foreground_color, Color::Yellow);
    EXPECT_EQ(renderRole(colored, Role::Danger).foreground_color, Color::Red);
    EXPECT_EQ(renderRole(colored, Role::Info).foreground_color, Color::Blue);
    EXPECT_EQ(renderRole(colored, Role::Muted).foreground_color, Color::Default);
    EXPECT_TRUE(renderRole(colored, Role::Muted).dim);

    for (const GlyphCapability g : {GlyphCapability::Unicode, GlyphCapability::Ascii}) {
        const Theme none(ColorCapability::None, g);
        for (const Role r : {Role::Accent, Role::Nominal, Role::Success, Role::Warning,
                             Role::Danger, Role::Info, Role::Muted}) {
            const auto p = renderRole(none, r);
            EXPECT_EQ(p.foreground_color, Color::Default);
            EXPECT_FALSE(p.dim);
        }
    }
}

// -------------------------------------------------------------------------
// 3.3 Centralized chrome glyphs, zero PUA/emoji, and verbatim domain data.
// -------------------------------------------------------------------------

TEST(ThemeChrome, ZeroNerdFontPuaOrEmojiCodepoints) {
    const Theme uni(ColorCapability::Ansi16, GlyphCapability::Unicode);
    const std::array<std::string_view, 13> tokens = {
        uni.groupRule(),
        uni.emDash(),
        uni.midDot(),
        uni.ellipsis(),
        uni.arrow(),
        uni.cursor(),
        render::glyph(render::Glyph::Enabled, uni),
        render::glyph(render::Glyph::Disabled, uni),
        render::glyph(render::Glyph::Unavailable, uni),
        render::glyph(render::Glyph::Unsigned, uni),
        render::glyph(render::Glyph::Ok, uni),
        render::glyph(render::Glyph::Marker, uni),
        render::glyph(render::Glyph::Essential, uni),
    };
    for (const std::string_view tok : tokens) {
        std::size_t off = 0;
        while (off < tok.size()) {
            const auto d = core::decodeUtf8At(tok, off);
            ASSERT_TRUE(d.valid) << tok;
            // Forbid BMP Private Use Area, Supplementary PUA, and Emoji blocks.
            EXPECT_FALSE(d.codepoint >= 0xE000U && d.codepoint <= 0xF8FFU) << tok;
            EXPECT_FALSE(d.codepoint >= 0xF0000U) << tok;
            EXPECT_FALSE(d.codepoint >= 0x1F300U && d.codepoint <= 0x1FAFFU) << tok;
            off += d.byteLength;
        }
    }
}

TEST(ThemeChrome, AsciiModeEmitsPureAsciiChromeWhilePreservingDomainUtf8Verbatim) {
    const Theme ascii(ColorCapability::Ansi16, GlyphCapability::Ascii);
    const Theme uni(ColorCapability::Ansi16, GlyphCapability::Unicode);

    // Group headings & chrome punctuation.
    EXPECT_EQ(uni.formatGroupHeading("USB"), "── USB ──");
    EXPECT_EQ(ascii.formatGroupHeading("USB"), "-- USB --");
    EXPECT_EQ(render::formatChrome("── usbhid ──", ascii), "-- usbhid --");
    EXPECT_EQ(render::formatChrome("Device service unavailable — showing read-only.", ascii),
              "Device service unavailable -- showing read-only.");

    // Domain values (CJK + accented Latin) are NEVER transliterated in Ascii mode.
    const std::string domainRow = "日本語デバイス Café — Fixture Root Hub";
    EXPECT_EQ(render::formatChrome(domainRow, ascii), "日本語デバイス Café -- Fixture Root Hub");

    // Full Devices view in Ascii mode with pure-ASCII domain data emits ZERO non-ASCII bytes.
    ftxui::Screen asciiScreen =
        ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(asciiScreen,
                  views::renderDevicesView(
                      {.activeTab = 0,
                       .filterInput = ftxui::text("filter devices..."),
                       .deviceList = ftxui::vbox({
                           views::renderDeviceRow(ascii.formatGroupHeading("USB"), false, true,
                                                  std::nullopt, Role::Muted, ascii),
                           views::renderDeviceRow("Mouse", true, true, render::Glyph::Enabled,
                                                  Role::Nominal, ascii),
                       }),
                       .detail = ftxui::text("Name: Mouse"),
                       .statusText = "Device service unavailable — showing read-only.",
                       .leftPaneWidth = 44,
                       .banner = "Device service unavailable — showing read-only.",
                       .bannerRole = Role::Warning,
                       .bannerGlyph = render::Glyph::Unavailable,
                       .terminalWidth = 80,
                       .viewLabel = "Bus"},
                      ascii));
    EXPECT_TRUE(screenIsAscii(asciiScreen)) << screenText(asciiScreen);
    EXPECT_NE(screenText(asciiScreen).find("Devices - Bus view"), std::string::npos);
    EXPECT_NE(screenText(asciiScreen).find("-- USB --"), std::string::npos);

    // Same view in Unicode + NO_COLOR (None + Unicode) is byte-identical to Ansi16 + Unicode.
    const Theme uniNoColor(ColorCapability::None, GlyphCapability::Unicode);
    auto makeDevices = [](const Theme& t) {
        ftxui::Screen s =
            ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
        ftxui::Render(s, views::renderDevicesView(
                             {.activeTab = 0,
                              .filterInput = ftxui::text("filter"),
                              .deviceList = ftxui::vbox({
                                  views::renderDeviceRow(t.formatGroupHeading("USB"), false, true,
                                                         std::nullopt, Role::Muted, t),
                                  views::renderDeviceRow("Mouse", true, true,
                                                         render::Glyph::Enabled, Role::Nominal, t),
                              }),
                              .detail = ftxui::text("Name: Mouse"),
                              .statusText = "Ready",
                              .leftPaneWidth = 44,
                              .terminalWidth = 80,
                              .viewLabel = "Bus"},
                             t));
        return s;
    };
    const auto uniColorScreen = makeDevices(uni);
    const auto uniNoColorScreen = makeDevices(uniNoColor);
    EXPECT_EQ(screenText(uniColorScreen), screenText(uniNoColorScreen));
    EXPECT_NE(screenText(uniColorScreen).find("Devices · Bus view"), std::string::npos);
    EXPECT_NE(screenText(uniColorScreen).find("── USB ──"), std::string::npos);
}

}  // namespace
}  // namespace devmgr::tui
