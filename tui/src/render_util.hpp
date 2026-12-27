#pragma once
#include <optional>     // std::optional
#include <string>       // std::string
#include <string_view>  // std::string_view
#include <utility>      // std::move

#include <ftxui/dom/elements.hpp>  // Element, hbox, text, size, border, separator
#include <ftxui/screen/pixel.hpp>  // Pixel

#include "tui/src/theme.hpp"

namespace devmgr::tui::render {

// Standard Unicode vs pure ASCII status glyphs (zero Nerd Font / PUA / emoji).
// Criticality markers ('#' / '~') remain ASCII in every mode so they never
// suffer ambiguous-width reflow.
inline std::string_view glyph(Glyph g, const Theme& theme) {
    const bool u = theme.unicodeGlyphs();
    switch (g) {
        case Glyph::Enabled:
            return u ? "●" : "+";
        case Glyph::Disabled:
            return u ? "○" : "-";
        case Glyph::Unavailable:
            return u ? "◌" : "?";
        case Glyph::Unsigned:
            return u ? "◉" : "!";
        case Glyph::Ok:
            return u ? "●" : "+";
        case Glyph::Marker:
            return u ? "◆" : "*";
        case Glyph::Essential:
            return "#";
        case Glyph::Important:
            return "~";
    }
    return "?";
}

// Degrades ONLY UI chrome punctuation (" — ", " · ", " → ", "── "/" ──", "…")
// when GlyphCapability::Ascii is active. Never transliterates hardware names,
// identifiers, paths, or other domain data.
[[nodiscard]] std::string formatChrome(std::string_view text, const Theme& theme);

// Single-row text that never wraps and never overflows, truncating on exact
// terminal display-cell boundaries with theme.ellipsis() ("…" or "...").
ftxui::Element elidedText(std::string text, const Theme& theme);

// One stationary menu-list row with consistent cursor, optional status glyph,
// optional criticality badge, and right-elision.
inline ftxui::Element menuRow(std::string_view label, bool selected, bool listFocused,
                              std::optional<Glyph> statusGlyph, std::optional<Role> role,
                              const Theme& theme, std::optional<Badge> badge = std::nullopt) {
    using namespace ftxui;
    std::string prefix = selected ? std::string(theme.cursor()) : "  ";
    if (statusGlyph) {
        prefix.append(glyph(*statusGlyph, theme));
        prefix.push_back(' ');
    }
    const std::optional<Role> bodyRole = selected ? std::optional{Role::Accent} : role;

    Element e;
    if (badge) {
        Element mark = text(std::string(glyph(badge->glyph, theme)) + " ") |
                       theme.decorate(badge->role) | bold;
        Element head = text(prefix);
        Element body = elidedText(std::string(label), theme) | ftxui::xflex;
        if (bodyRole) {
            head = head | theme.decorate(*bodyRole);
            body = body | theme.decorate(*bodyRole);
        }
        e = hbox({std::move(head), std::move(mark), std::move(body)});
    } else {
        e = elidedText(prefix + std::string(label), theme);
        if (bodyRole) e = e | theme.decorate(*bodyRole);
    }
    if (selected) {
        e = e | bold;
        if (listFocused) e = e | inverted;
    }
    return e;
}

// Detail key/value row with a fixed-width label column (§5.2).
inline ftxui::Element kvRow(std::string_view label, std::string_view value, int labelWidth) {
    using namespace ftxui;
    return hbox({
        text(std::string(label)) | size(WIDTH, EQUAL, labelWidth),
        text("  "),
        text(std::string(value)) | flex,
    });
}

// Major-region frame (§4.3: borders on major regions only). Unicode box border
// in Unicode glyph mode; pure ASCII '+' frame in Ascii glyph mode.
inline ftxui::Element regionFrame(ftxui::Element inner, const Theme& theme) {
    using namespace ftxui;
    if (theme.asciiBorders()) {
        Pixel p;
        p.character = "+";
        return inner | borderWith(p);
    }
    return border(std::move(inner));
}

// Horizontal separator that degrades to an ASCII '-' rule in Ascii glyph mode.
inline ftxui::Element hsep(const Theme& theme) {
    using namespace ftxui;
    if (theme.asciiBorders()) {
        Pixel p;
        p.character = "-";
        return separator(p);
    }
    return separator();
}

// Vertical scroll frame that omits FTXUI's hardcoded Unicode '┃' indicator in
// Ascii glyph mode so zero non-ASCII UI chrome is emitted.
inline ftxui::Element scrollFrame(ftxui::Element inner, const Theme& theme) {
    using namespace ftxui;
    if (theme.asciiBorders()) return std::move(inner) | yframe | flex;
    return std::move(inner) | vscroll_indicator | yframe | flex;
}

}  // namespace devmgr::tui::render
