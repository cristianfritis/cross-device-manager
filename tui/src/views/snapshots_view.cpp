#include "tui/src/views/snapshots_view.hpp"

#include <algorithm>
#include <string>
#include <utility>  // std::move

#include "devmgr/core/terminal_width.hpp"
#include "tui/src/render_util.hpp"  // render::hsep, render::regionFrame
#include "tui/src/views/detail_pane.hpp"
#include "tui/src/views/legend.hpp"
#include "tui/src/views/status_bar.hpp"
#include "tui/src/views/tab_bar.hpp"

namespace devmgr::tui::views {

namespace {

// The body is either the preview modal or the master-detail split, and the
// split may carry a guidance panel — three shapes that have nothing to say to
// each other, lifted out so the top-level renderer reads as the linear list of
// rows it actually is.
void appendBody(SnapshotsView& v, const Theme& theme, ftxui::Elements& top) {
    using namespace ftxui;
    const int fullInterior = v.terminalWidth > 2 ? v.terminalWidth - 2 : 78;
    if (v.showPreview) {
        top.push_back(
            render::regionFrame(
                renderWrappedLines(v.previewLines, {.interiorWidth = fullInterior}, theme), theme) |
            flex);
        return;
    }
    top.push_back(hbox({
                      render::regionFrame(
                          vbox({
                              std::move(v.filterInput),
                              render::elidedText(" Config backup only (not firmware)", theme) |
                                  theme.decorate(Role::Muted),
                              render::hsep(theme),
                              render::scrollFrame(std::move(v.list), theme),
                          }) | size(WIDTH, EQUAL, v.leftPaneWidth),
                          theme),
                      render::regionFrame(std::move(v.detail), theme) | flex,
                  }) |
                  flex);
    // Recovery guidance for the last restore that did not fully converge
    // (snapshot-ui spec): durable, not a transient status line — it carries
    // the safety id and the exact command back. Keep its natural wrapped
    // height (capped at 6 interior rows) so the CLI recovery command is never
    // clipped below the fold on an 80x24 terminal.
    if (v.guidanceLines.empty()) return;
    const auto wrapCols = static_cast<std::size_t>(std::max(1, fullInterior));
    Elements guidanceEls;
    for (const auto& line : v.guidanceLines) {
        const std::string formatted = render::formatChrome(line, theme);
        for (const auto& seg : core::wrapToWidth(formatted, wrapCols)) {
            guidanceEls.push_back(render::elidedText(seg, theme));
        }
    }
    const int contentRows = std::clamp(static_cast<int>(guidanceEls.size()), 1, 6);
    top.push_back(render::regionFrame(
        vbox(std::move(guidanceEls)) | size(HEIGHT, LESS_THAN, contentRows + 1), theme));
}
// `s=create…` and `h=history` carry shorter spellings because this is the
// longest legend in the app: with the diagnostics key it wants 96 columns, and
// the minimum supported terminal is 80.
std::vector<LegendEntry> snapshotsLegend(bool diagnosable, const Theme& theme) {
    const std::string createFull = "s=create" + std::string(theme.ellipsis());
    std::vector<LegendEntry> keys{"/=filter", {createFull, "s=create"}, "r=restore",
                                  "d=diff",   {"h=history", "h=hist"},  "x=delete"};
    if (diagnosable) keys.emplace_back("i=diagnostics", "i=diag");
    keys.emplace_back("q=quit");
    return keys;
}
}  // namespace

ftxui::Element renderSnapshotsView(SnapshotsView v, const Theme& theme) {
    using namespace ftxui;
    const bool diagnosable = !v.diagnosticLines.empty();
    Elements top = {
        renderTabBar(v.activeTab, theme),
        text(fitLegend("Snapshots", snapshotsLegend(diagnosable, theme), v.terminalWidth,
                       theme.ellipsis())) |
            bold,
    };
    if (!v.banner.empty()) {
        std::string bannerLine = " ";
        if (v.bannerGlyph) bannerLine += std::string(render::glyph(*v.bannerGlyph, theme)) + " ";
        bannerLine += render::formatChrome(v.banner, theme) + " ";
        Element banner = render::elidedText(bannerLine, theme);
        if (v.bannerRole) banner = banner | theme.decorate(*v.bannerRole);
        top.push_back(std::move(banner));
    }
    top.push_back(render::hsep(theme));
    appendBody(v, theme, top);
    // Diagnostics region (design D4): a muted header and a rule, NOT a box, sat
    // above the status bar so the status line keeps the bottom edge (§3.2).
    // Byte-identical composition to the Updates view's region — the parity test
    // asserts both reveal the same lines.
    if (diagnosable && v.showDiagnostics) {
        top.push_back(render::hsep(theme));
        top.push_back(text(" -- Diagnostics -- ") | theme.decorate(Role::Muted));
        for (const auto& line : v.diagnosticLines)
            top.push_back(render::elidedText(" " + line, theme));
    }
    top.push_back(renderStatusBar(v.statusText, v.statusRole, theme));
    return vbox(std::move(top)) | flex;
}

}  // namespace devmgr::tui::views
