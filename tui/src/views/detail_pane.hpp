#pragma once
#include <optional>
#include <string>
#include <vector>

#include <ftxui/dom/elements.hpp>  // Element

#include "devmgr/app/detail_document.hpp"
#include "tui/src/theme.hpp"

namespace devmgr::tui::views {

// Threshold below which detail rows stack muted `Label:` above full-width
// wrapped values (e.g. 80x24 where the detail pane interior is ~32 cols).
// At >= 48 cols, rows render aligned `Label:  value` with hanging indentation.
constexpr int kDetailNarrowThreshold = 48;

struct DetailPaneState {
    int scrollOffset = 0;    // 0-based line index at top of viewport
    bool focused = false;    // true when Detail pane owns keyboard focus
    int interiorWidth = 0;   // available columns inside the detail frame (<=0 -> wide default)
    int viewportHeight = 0;  // visible rows inside the detail frame (<=0 -> unbounded)
};

// One rendered line produced by layoutDetailDocument().
struct RenderedDetailLine {
    std::string labelPrefix;  // optional muted label or hanging indent prefix
    std::string valueText;    // primary/value or heading text
    std::optional<Role> valueRole;
    bool bold = false;
};

// Pure layout function: flattens a DetailDocument into width-bounded wrapped
// display lines with zero card-like sub-boxes.
[[nodiscard]] std::vector<RenderedDetailLine> layoutDetailDocument(const app::DetailDocument& doc,
                                                                   int interiorWidth,
                                                                   bool asciiChrome = false);

// Clamps a requested scroll offset to [0, max(0, totalLines - viewportHeight)].
[[nodiscard]] int clampDetailScroll(int offset, int totalLines, int viewportHeight);

// Renders a typed DetailDocument with cell-width-aware wrapping, bounded
// vertical scrolling (yframe + vscroll_indicator), and a non-color focus/scroll
// cue when focused or overflowing.
ftxui::Element renderDetailDocument(const app::DetailDocument& doc, const DetailPaneState& state,
                                    const Theme& theme);

// Renders wrapped plain lines bounded to `state.interiorWidth` (used for
// Snapshots diff, preview modal, and recovery guidance).
ftxui::Element renderWrappedLines(const std::vector<std::string>& lines,
                                  const DetailPaneState& state, const Theme& theme);

// Legacy flat-line overload retained for render tests that construct simple
// synthetic detail lines directly.
ftxui::Element renderDetailPane(const std::vector<std::string>& lines, const Theme& theme);

}  // namespace devmgr::tui::views
