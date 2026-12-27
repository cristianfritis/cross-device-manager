#include "tui/src/views/detail_pane.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "devmgr/core/terminal_width.hpp"
#include "tui/src/render_util.hpp"

namespace devmgr::tui::views {
namespace {

constexpr int kDefaultWideInterior = 60;
constexpr std::size_t kMinValueCols = 16;
constexpr std::size_t kMaxWideLabelCols = 18;

int effectiveWrapWidth(int interiorWidth) {
    if (interiorWidth <= 0) return kDefaultWideInterior;
    // Reserve 1 column for vscroll_indicator so wrapped text never collides
    // with the scrollbar or right frame border.
    return std::max(1, interiorWidth - 1);
}

std::size_t computeWideLabelWidth(const app::DetailDocument& doc, std::size_t wrapCols) {
    std::size_t maxLabel = 0;
    for (const auto& sec : doc.sections) {
        for (const auto& row : sec.rows) {
            if (row.label.empty()) continue;
            maxLabel = std::max(maxLabel, core::displayWidth(row.label) + 2U);  // "Label: "
        }
    }
    const std::size_t maxAllowed =
        wrapCols > kMinValueCols ? std::min(kMaxWideLabelCols, wrapCols - kMinValueCols) : 1U;
    return std::clamp<std::size_t>(maxLabel + 1U, 1U, maxAllowed);
}

std::optional<Role> roleForRow(const app::DetailRow& row) {
    if (row.kind == app::DetailRowKind::Warning) return Role::Warning;
    return std::nullopt;
}

void appendNarrowRow(std::vector<RenderedDetailLine>& out, const app::DetailRow& row,
                     std::size_t wrapCols, const Theme& chromeTheme) {
    const auto role = roleForRow(row);
    if (!row.label.empty()) {
        for (auto& l : core::wrapToWidth(row.label + ":", wrapCols)) {
            out.push_back(RenderedDetailLine{
                .labelPrefix = std::move(l), .valueText = {}, .valueRole = std::nullopt});
        }
    }
    const std::string formatted = render::formatChrome(row.value, chromeTheme);
    for (auto& v : core::wrapToWidth(formatted, wrapCols)) {
        out.push_back(
            RenderedDetailLine{.labelPrefix = {}, .valueText = std::move(v), .valueRole = role});
    }
}

void appendWideRow(std::vector<RenderedDetailLine>& out, const app::DetailRow& row,
                   std::size_t wrapCols, std::size_t labelCols, const Theme& chromeTheme) {
    const auto role = roleForRow(row);
    const std::string formatted = render::formatChrome(row.value, chromeTheme);
    if (row.label.empty()) {
        for (auto& v : core::wrapToWidth(formatted, wrapCols)) {
            out.push_back(RenderedDetailLine{
                .labelPrefix = {}, .valueText = std::move(v), .valueRole = role});
        }
        return;
    }
    const std::string rawLabel = row.label + ":";
    const std::size_t labelW = core::displayWidth(rawLabel);
    if (labelW + 1U >= labelCols && labelW + kMinValueCols > wrapCols) {
        appendNarrowRow(out, row, wrapCols, chromeTheme);
        return;
    }
    const std::size_t effectiveLabelCols = std::max(labelCols, labelW + 2U);
    const std::size_t valCols = wrapCols > effectiveLabelCols ? wrapCols - effectiveLabelCols : 1U;
    const auto wrapped = core::wrapToWidth(formatted, valCols);
    const std::string firstPrefix = core::padToWidth(rawLabel, effectiveLabelCols, "");
    const std::string indent(effectiveLabelCols, ' ');
    for (std::size_t i = 0; i < wrapped.size(); ++i) {
        out.push_back(RenderedDetailLine{.labelPrefix = i == 0 ? firstPrefix : indent,
                                         .valueText = wrapped[i],
                                         .valueRole = role});
    }
}

ftxui::Element renderLineElement(const RenderedDetailLine& line, const Theme& theme) {
    using namespace ftxui;
    if (line.labelPrefix.empty() && line.valueText.empty()) return text("");
    if (line.labelPrefix.empty()) {
        Element val = text(line.valueText);
        if (line.valueRole) val = val | theme.decorate(*line.valueRole);
        if (line.bold) val = val | bold;
        return val;
    }
    if (line.valueText.empty()) {
        return text(line.labelPrefix) | theme.decorate(Role::Muted);
    }
    Element lbl = text(line.labelPrefix) | theme.decorate(Role::Muted);
    Element val = text(line.valueText);
    if (line.valueRole) val = val | theme.decorate(*line.valueRole);
    if (line.bold) val = val | bold;
    return hbox({std::move(lbl), std::move(val)});
}

std::string buildCueText(bool focused, int clamped, int bodyHeight, int total) {
    const int endLine = std::min(total, clamped + bodyHeight);
    if (focused) {
        if (total > bodyHeight) {
            return "[Detail] " + std::to_string(clamped + 1) + "-" + std::to_string(endLine) + "/" +
                   std::to_string(total) + " (Esc: list)";
        }
        return "[Detail] (Esc: list)";
    }
    return "More: " + std::to_string(clamped + 1) + "-" + std::to_string(endLine) + "/" +
           std::to_string(total) + " (Tab: detail)";
}

void appendSectionLines(std::vector<RenderedDetailLine>& out, const app::DetailSection& section,
                        std::size_t wrapCols, std::size_t labelCols, bool narrow,
                        const Theme& chromeTheme) {
    if (!section.title.empty()) {
        for (auto& h : core::wrapToWidth(section.title, wrapCols)) {
            out.push_back(RenderedDetailLine{.labelPrefix = {},
                                             .valueText = std::move(h),
                                             .valueRole = std::nullopt,
                                             .bold = true});
        }
    }
    for (const auto& row : section.rows) {
        if (narrow)
            appendNarrowRow(out, row, wrapCols, chromeTheme);
        else
            appendWideRow(out, row, wrapCols, labelCols, chromeTheme);
    }
}

}  // namespace

std::vector<RenderedDetailLine> layoutDetailDocument(const app::DetailDocument& doc,
                                                     int interiorWidth, bool asciiChrome) {
    const auto wrapCols = static_cast<std::size_t>(effectiveWrapWidth(interiorWidth));
    const Theme chromeTheme(ColorCapability::None,
                            asciiChrome ? GlyphCapability::Ascii : GlyphCapability::Unicode);
    std::vector<RenderedDetailLine> out;
    if (doc.emptyMessage.has_value()) {
        const std::string formatted = render::formatChrome(*doc.emptyMessage, chromeTheme);
        for (auto& l : core::wrapToWidth(formatted, wrapCols)) {
            out.push_back(RenderedDetailLine{
                .labelPrefix = {}, .valueText = std::move(l), .valueRole = Role::Muted});
        }
        return out;
    }
    const bool narrow = static_cast<int>(wrapCols) < kDetailNarrowThreshold;
    const std::size_t labelCols = narrow ? 0U : computeWideLabelWidth(doc, wrapCols);
    bool emittedSection = false;
    if (doc.headerTitle.has_value() && !doc.headerTitle->empty()) {
        for (auto& h :
             core::wrapToWidth(render::formatChrome(*doc.headerTitle, chromeTheme), wrapCols)) {
            out.push_back(RenderedDetailLine{.labelPrefix = {},
                                             .valueText = std::move(h),
                                             .valueRole = Role::Accent,
                                             .bold = true});
        }
        if (!doc.headerBadges.empty()) {
            std::string badgeLine;
            for (const auto& b : doc.headerBadges) {
                if (!badgeLine.empty())
                    badgeLine += "  " + std::string(chromeTheme.midDot()) + "  ";
                badgeLine += "[" + b + "]";
            }
            for (auto& bl : core::wrapToWidth(badgeLine, wrapCols)) {
                out.push_back(RenderedDetailLine{.labelPrefix = {},
                                                 .valueText = std::move(bl),
                                                 .valueRole = Role::Muted,
                                                 .bold = false});
            }
        }
        emittedSection = true;
    }
    for (const auto& section : doc.sections) {
        if (section.rows.empty()) continue;
        if (emittedSection) out.emplace_back();
        emittedSection = true;
        appendSectionLines(out, section, wrapCols, labelCols, narrow, chromeTheme);
    }
    return out;
}

int clampDetailScroll(int offset, int totalLines, int viewportHeight) {
    if (viewportHeight <= 0 || totalLines <= viewportHeight) return 0;
    return std::clamp(offset, 0, totalLines - viewportHeight);
}

ftxui::Element renderDetailDocument(const app::DetailDocument& doc, const DetailPaneState& state,
                                    const Theme& theme) {
    using namespace ftxui;
    const auto lines = layoutDetailDocument(doc, state.interiorWidth, theme.asciiBorders());
    const int total = static_cast<int>(lines.size());
    const bool unbounded = state.viewportHeight <= 0;
    const bool overflows = !unbounded && total > state.viewportHeight;
    const bool showCue = state.focused || overflows;
    const int bodyHeight =
        unbounded ? total : std::max(1, state.viewportHeight - (showCue ? 1 : 0));
    const int clamped = clampDetailScroll(state.scrollOffset, total, bodyHeight);
    const int maxOffset = std::max(0, total - bodyHeight);
    const float relY =
        maxOffset > 0 ? static_cast<float>(clamped) / static_cast<float>(maxOffset) : 0.0F;

    Elements body;
    body.reserve(lines.size());
    for (const auto& line : lines) body.push_back(renderLineElement(line, theme));
    Element scrollArea =
        render::scrollFrame(vbox(std::move(body)) | focusPositionRelative(0.0F, relY), theme);
    if (!showCue) return scrollArea;

    Element cue =
        render::elidedText(buildCueText(state.focused, clamped, bodyHeight, total), theme);
    if (state.focused) {
        cue = cue | theme.decorate(Role::Accent) | bold | inverted;
    } else {
        cue = cue | theme.decorate(Role::Muted);
    }
    return vbox({std::move(scrollArea), std::move(cue)}) | flex;
}

ftxui::Element renderWrappedLines(const std::vector<std::string>& lines,
                                  const DetailPaneState& state, const Theme& theme) {
    using namespace ftxui;
    const auto wrapCols = static_cast<std::size_t>(effectiveWrapWidth(state.interiorWidth));
    std::vector<std::string> wrapped;
    for (const auto& line : lines) {
        const std::string formatted = render::formatChrome(line, theme);
        for (auto& seg : core::wrapToWidth(formatted, wrapCols)) wrapped.push_back(std::move(seg));
    }
    const int total = static_cast<int>(wrapped.size());
    const int clamped = std::clamp(state.scrollOffset, 0, std::max(0, total - 1));
    const float relY =
        total > 1 ? static_cast<float>(clamped) / static_cast<float>(total - 1) : 0.0F;
    Elements els;
    els.reserve(wrapped.size());
    for (const auto& seg : wrapped) els.push_back(render::elidedText(seg, theme));
    return render::scrollFrame(vbox(std::move(els)) | focusPositionRelative(0.0F, relY), theme);
}

ftxui::Element renderDetailPane(const std::vector<std::string>& lines, const Theme& theme) {
    using namespace ftxui;
    Elements els;
    els.reserve(lines.size());
    for (const auto& line : lines) els.push_back(render::elidedText(line, theme));
    return vbox(std::move(els)) | flex;
}

}  // namespace devmgr::tui::views
