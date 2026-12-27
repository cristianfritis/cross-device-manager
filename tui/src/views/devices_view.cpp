#include "tui/src/views/devices_view.hpp"

#include <string>
#include <utility>  // std::move
#include <vector>

#include "tui/src/views/legend.hpp"
#include "tui/src/views/status_bar.hpp"
#include "tui/src/views/tab_bar.hpp"

namespace devmgr::tui::views {

namespace {
std::vector<LegendEntry> devicesLegend(bool diagnosable, bool kernelLogSupported) {
    std::vector<LegendEntry> keys{
        {"/=filter", "/=filt"}, "v=view", {"r=refresh", "r=ref"}, {"e=enable/disable", "e=en/dis"},
        {"U=unbind", "U=unb"},  "B=bind",
    };
    if (kernelLogSupported) keys.emplace_back("L=log");
    keys.emplace_back("[/]=width", "[]");
    if (diagnosable) keys.emplace_back("i=diagnostics", "i=diag");
    keys.emplace_back("q=quit");
    return keys;
}

std::string markerLegendLine(const Theme& theme) {
    const std::string active = std::string(render::glyph(render::Glyph::Enabled, theme));
    const std::string disabled = std::string(render::glyph(render::Glyph::Disabled, theme));
    const std::string err = std::string(render::glyph(render::Glyph::Unsigned, theme));
    const std::string ess = std::string(render::glyph(render::Glyph::Essential, theme));
    const std::string imp = std::string(render::glyph(render::Glyph::Important, theme));
    return " Markers: " + ess + " essential  " + imp + " in-use  " + active + " active  " +
           disabled + " disabled  " + err + " error";
}
}  // namespace

ftxui::Element renderDeviceRow(const std::string& label, bool selected, bool listFocused,
                               std::optional<render::Glyph> statusGlyph, std::optional<Role> role,
                               const Theme& theme, std::optional<render::Badge> badge) {
    // Reserve the 2-cell criticality badge slot on unbadged device rows (those
    // carrying a status glyph) so badged and unbadged rows start at the exact
    // same terminal column, matching renderModuleRow().
    std::string alignedLabel = label;
    if (statusGlyph.has_value() && !badge.has_value()) alignedLabel.insert(0, "  ");
    return render::menuRow(alignedLabel, selected, listFocused, statusGlyph, role, theme, badge);
}

ftxui::Element renderDevicesView(DevicesView v, const Theme& theme) {
    using namespace ftxui;
    // Structure and decorators are the prior in-closure composition unchanged;
    // only the status line is now framed via views::renderStatusBar (identical
    // reverse-video output) so the theme is consumed here too. The availability
    // banner and the diagnostics region below are the Updates view's, verbatim —
    // same rows, same order, same legend rule.
    const bool diagnosable = !v.diagnosticLines.empty();
    const std::string title = "Devices " + std::string(theme.midDot()) + " " +
                              (v.viewLabel.empty() ? std::string("Bus") : v.viewLabel) + " view";
    Elements top = {
        renderTabBar(v.activeTab, theme),
        text(fitLegend(title, devicesLegend(diagnosable, v.kernelLogSupported), v.terminalWidth,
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
    Elements leftBody = {std::move(v.filterInput)};
    if (!v.countSummary.empty()) {
        leftBody.push_back(render::elidedText(" " + v.countSummary, theme) |
                           theme.decorate(Role::Muted));
    }
    leftBody.push_back(render::hsep(theme));
    leftBody.push_back(render::scrollFrame(std::move(v.deviceList), theme));
    top.push_back(hbox({
                      render::regionFrame(
                          vbox(std::move(leftBody)) | size(WIDTH, EQUAL, v.leftPaneWidth), theme),
                      render::regionFrame(std::move(v.detail), theme) | flex,
                  }) |
                  flex);
    top.push_back(render::elidedText(markerLegendLine(theme), theme) | theme.decorate(Role::Muted));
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
