#pragma once
#include <cstdint>  // std::uint8_t
#include <string>
#include <string_view>

#include <ftxui/dom/elements.hpp>  // Decorator, color, dim, nothing
#include <ftxui/screen/color.hpp>  // Color

#include "tui/src/semantics.hpp"  // Role (toolkit-free)

namespace devmgr::tui {

// Orthogonal terminal capabilities (tui-presentation spec):
//   ColorCapability controls ANSI 16-color styling only (NO_COLOR disables
//   color without altering the glyph tier).
//   GlyphCapability controls UI chrome punctuation, borders, and status glyphs
//   (never transliterating domain values such as device names or paths).
enum class ColorCapability : std::uint8_t { Ansi16, None };
enum class GlyphCapability : std::uint8_t { Unicode, Ascii };

// Legacy 3-state view retained for existing render test call sites.
enum class ColorMode : std::uint8_t { Full, Mono, Plain };

// Explicit environment snapshot for pure, deterministic capability classification.
struct TerminalEnv {
    bool isTty = true;
    bool noColor = false;           // NO_COLOR present and non-empty
    std::string term;               // TERM
    std::string lcAll;              // LC_ALL
    std::string lcCtype;            // LC_CTYPE
    std::string lang;               // LANG
    std::string termProgram;        // TERM_PROGRAM
    bool hasSsh = false;            // SSH_CONNECTION or SSH_TTY non-empty
    bool hasTmux = false;           // TMUX non-empty
    bool hasScreen = false;         // STY non-empty
    bool hasGraphicalHint = false;  // KONSOLE_VERSION / VTE_VERSION / KITTY_WINDOW_ID / etc.
};

struct CliFlags {
    bool noColor = false;  // --no-color
    bool ascii = false;    // --ascii (always forces None + Ascii)
    bool unicode = false;  // --unicode (opts in where locale & terminal are compatible)
};

struct TerminalResolution {
    ColorCapability color = ColorCapability::Ansi16;
    GlyphCapability glyphs = GlyphCapability::Ascii;
    std::string reason;
};

// Presentation-only: maps semantic roles to FTXUI decorators and centralizes
// UI chrome punctuation, borders, and status symbols for Unicode vs Ascii.
class Theme {
   public:
    Theme() = default;

    Theme(ColorCapability color, GlyphCapability glyphs, std::string reason = {})
        : color_(color), glyphs_(glyphs), reason_(std::move(reason)) {}

    // Compatibility constructor for legacy call sites:
    //   Plain -> None + Ascii
    //   Mono  -> None + (unicodeGlyphs ? Unicode : Ascii)
    //   Full  -> Ansi16 + (unicodeGlyphs ? Unicode : Ascii)
    Theme(ColorMode mode, bool unicodeGlyphs)
        : color_(mode == ColorMode::Full ? ColorCapability::Ansi16 : ColorCapability::None),
          glyphs_(mode == ColorMode::Plain
                      ? GlyphCapability::Ascii
                      : (unicodeGlyphs ? GlyphCapability::Unicode : GlyphCapability::Ascii)) {}

    // Pure capability classifier (no std::getenv / isatty calls).
    [[nodiscard]] static TerminalResolution classify(const TerminalEnv& env, const CliFlags& flags);

    // Reads process environment once at startup, resolves capabilities, and
    // logs the structured resolution reason via spdlog::debug only (never stdout).
    [[nodiscard]] static Theme resolve(bool noColorFlag, bool asciiFlag, bool unicodeOptIn);

    [[nodiscard]] ColorCapability colorCapability() const { return color_; }
    [[nodiscard]] GlyphCapability glyphCapability() const { return glyphs_; }
    [[nodiscard]] const std::string& resolutionReason() const { return reason_; }

    [[nodiscard]] ColorMode mode() const {
        if (color_ == ColorCapability::Ansi16) return ColorMode::Full;
        return glyphs_ == GlyphCapability::Unicode ? ColorMode::Mono : ColorMode::Plain;
    }
    [[nodiscard]] bool colored() const { return color_ == ColorCapability::Ansi16; }
    [[nodiscard]] bool asciiBorders() const { return glyphs_ == GlyphCapability::Ascii; }
    [[nodiscard]] bool unicodeGlyphs() const { return glyphs_ == GlyphCapability::Unicode; }

    // Centralized UI chrome punctuation (standard Unicode vs pure ASCII).
    // Zero Nerd Font / Private Use Area (PUA) or emoji codepoints.
    [[nodiscard]] std::string_view groupRule() const { return unicodeGlyphs() ? "──" : "--"; }
    [[nodiscard]] std::string_view emDash() const { return unicodeGlyphs() ? "—" : "--"; }
    [[nodiscard]] std::string_view midDot() const { return unicodeGlyphs() ? "·" : "-"; }
    [[nodiscard]] std::string_view ellipsis() const { return unicodeGlyphs() ? "…" : "..."; }
    [[nodiscard]] std::string_view arrow() const { return unicodeGlyphs() ? "→" : "->"; }
    [[nodiscard]] std::string_view cursor() const { return "> "; }

    [[nodiscard]] std::string formatGroupHeading(std::string_view name) const {
        const std::string_view rule = groupRule();
        std::string out;
        out.reserve(rule.size() * 2U + name.size() + 2U);
        out.append(rule);
        out.push_back(' ');
        out.append(name);
        out.push_back(' ');
        out.append(rule);
        return out;
    }

    // Decorator for a semantic role. Identity when ColorCapability::None.
    [[nodiscard]] ftxui::Decorator decorate(Role role) const;

   private:
    ColorCapability color_ = ColorCapability::Ansi16;
    GlyphCapability glyphs_ = GlyphCapability::Ascii;
    std::string reason_;
};

}  // namespace devmgr::tui
