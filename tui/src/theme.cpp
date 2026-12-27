#include "tui/src/theme.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>  // std::getenv
#include <string>
#include <string_view>

#ifndef _WIN32
#include <unistd.h>  // isatty, STDOUT_FILENO
#endif

#include <spdlog/spdlog.h>

namespace devmgr::tui {
namespace {

std::string envString(const char* name) {
    const char* val = std::getenv(name);
    return val != nullptr ? std::string(val) : std::string{};
}

bool envNonEmpty(const char* name) {
    const char* val = std::getenv(name);
    return val != nullptr && !std::string_view(val).empty();
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool isUtf8Locale(const TerminalEnv& env) {
    const std::string_view effective = !env.lcAll.empty()     ? std::string_view(env.lcAll)
                                       : !env.lcCtype.empty() ? std::string_view(env.lcCtype)
                                                              : std::string_view(env.lang);
    const std::string lower = toLowerAscii(effective);
    return lower.find("utf-8") != std::string::npos || lower.find("utf8") != std::string::npos;
}

bool isMultiplexedTerm(std::string_view term) {
    return term.starts_with("tmux") || term.starts_with("screen");
}

bool isDirectGraphicalTerm(std::string_view term) {
    static constexpr std::array<std::string_view, 13> kAllowedTerms = {
        "xterm-kitty", "alacritty",        "alacritty-direct", "foot",
        "foot-extra",  "foot-direct",      "wezterm",          "xterm-ghostty",
        "konsole",     "konsole-256color", "gnome-256color",   "vte-256color",
        "rio",
    };
    return std::ranges::any_of(kAllowedTerms, [term](std::string_view t) { return term == t; });
}

bool isAllowedTermProgram(std::string_view program) {
    static constexpr std::array<std::string_view, 11> kAllowedPrograms = {
        "Apple_Terminal", "iTerm.app", "WezTerm", "ghostty", "vscode", "foot",
        "alacritty",      "konsole",   "kitty",   "rio",     "Hyper",
    };
    return std::ranges::any_of(kAllowedPrograms,
                               [program](std::string_view p) { return program == p; });
}

bool isAllowlistedGraphicalTerminal(const TerminalEnv& env) {
    if (!env.isTty || env.hasSsh || env.hasTmux || env.hasScreen) return false;
    if (isMultiplexedTerm(env.term)) return false;
    if (isDirectGraphicalTerm(env.term)) return true;
    const bool xtermFamily =
        env.term == "xterm-256color" || env.term == "xterm-direct" || env.term == "xterm";
    if (!xtermFamily) return false;
    return env.hasGraphicalHint || isAllowedTermProgram(env.termProgram);
}

TerminalEnv readProcessTerminalEnv() {
    TerminalEnv env;
#ifndef _WIN32
    env.isTty = (isatty(STDOUT_FILENO) == 1);
#endif
    env.noColor = envNonEmpty("NO_COLOR");
    env.term = envString("TERM");
    env.lcAll = envString("LC_ALL");
    env.lcCtype = envString("LC_CTYPE");
    env.lang = envString("LANG");
    env.termProgram = envString("TERM_PROGRAM");
    env.hasSsh = envNonEmpty("SSH_CONNECTION") || envNonEmpty("SSH_TTY");
    env.hasTmux = envNonEmpty("TMUX");
    env.hasScreen = envNonEmpty("STY");
    env.hasGraphicalHint = envNonEmpty("KONSOLE_VERSION") || envNonEmpty("VTE_VERSION") ||
                           envNonEmpty("KITTY_WINDOW_ID") || envNonEmpty("ALACRITTY_WINDOW_ID") ||
                           envNonEmpty("WEZTERM_PANE") || envNonEmpty("GHOSTTY_RESOURCES_DIR") ||
                           envNonEmpty("WT_SESSION");
    return env;
}

}  // namespace

TerminalResolution Theme::classify(const TerminalEnv& env, const CliFlags& flags) {
    if (flags.ascii) {
        return {.color = ColorCapability::None,
                .glyphs = GlyphCapability::Ascii,
                .reason = "cli:--ascii"};
    }
    if (env.term == "dumb") {
        return {.color = ColorCapability::None,
                .glyphs = GlyphCapability::Ascii,
                .reason = "env:TERM=dumb"};
    }

    const ColorCapability color =
        (flags.noColor || env.noColor) ? ColorCapability::None : ColorCapability::Ansi16;
    const std::string colorTag = (flags.noColor) ? "cli:--no-color"
                                 : (env.noColor) ? "env:NO_COLOR"
                                                 : "ansi16";

    if (env.term == "linux") {
        return {.color = color,
                .glyphs = GlyphCapability::Ascii,
                .reason = colorTag + "+env:TERM=linux"};
    }
    if (!isUtf8Locale(env)) {
        return {.color = color,
                .glyphs = GlyphCapability::Ascii,
                .reason = colorTag + "+env:non-utf8-locale"};
    }
    if (flags.unicode) {
        return {.color = color,
                .glyphs = GlyphCapability::Unicode,
                .reason = colorTag + "+cli:--unicode"};
    }
    if (isAllowlistedGraphicalTerminal(env)) {
        return {.color = color,
                .glyphs = GlyphCapability::Unicode,
                .reason = colorTag + "+allowlist:graphical-utf8"};
    }
    return {.color = color,
            .glyphs = GlyphCapability::Ascii,
            .reason = colorTag + "+fallback:unverified-terminal"};
}

Theme Theme::resolve(bool noColorFlag, bool asciiFlag, bool unicodeOptIn) {
    const TerminalEnv env = readProcessTerminalEnv();
    const CliFlags flags{.noColor = noColorFlag, .ascii = asciiFlag, .unicode = unicodeOptIn};
    const TerminalResolution res = classify(env, flags);
    spdlog::debug("tui theme resolved: color={} glyphs={} reason={}",
                  res.color == ColorCapability::Ansi16 ? "ansi16" : "none",
                  res.glyphs == GlyphCapability::Unicode ? "unicode" : "ascii", res.reason);
    return {res.color, res.glyphs, res.reason};
}

ftxui::Decorator Theme::decorate(Role role) const {
    using namespace ftxui;
    if (color_ != ColorCapability::Ansi16) return [](Element e) { return e; };
    switch (role) {
        case Role::Accent:
            return color(Color::Cyan);
        case Role::Nominal:
            // Active/ordinary resting state uses the terminal's default
            // foreground for maximum contrast and avoids implying verified
            // hardware health via green (DESIGN.md §4.1).
            return [](Element e) { return e; };
        case Role::Success:
            return color(Color::Green);
        case Role::Warning:
            return color(Color::Yellow);
        case Role::Danger:
            return color(Color::Red);
        case Role::Info:
            return color(Color::Blue);
        case Role::Muted:
            return dim;
    }
    return [](Element e) { return e; };
}

}  // namespace devmgr::tui
