#include "tui/src/render_util.hpp"

#include <cstddef>
#include <memory>  // std::make_shared
#include <string>
#include <string_view>
#include <utility>  // std::move

#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include "devmgr/core/terminal_width.hpp"

namespace devmgr::tui::render {
namespace {

std::string flattenControlChars(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return s;
}

void replaceAll(std::string& s, std::string_view from, std::string_view to) {
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

class ElidedText : public ftxui::Node {
   public:
    ElidedText(std::string text, std::string ellipsis)
        : text_(std::move(text)), ellipsis_(std::move(ellipsis)) {}

    void ComputeRequirement() override {
        requirement_.min_x = 1;
        requirement_.min_y = 1;
    }

    void Render(ftxui::Screen& screen) override {
        const int y = box_.y_min;
        if (y > box_.y_max) return;
        const int width = box_.x_max - box_.x_min + 1;
        if (width <= 0) return;

        const std::string rendered =
            core::truncateToWidth(text_, static_cast<std::size_t>(width), ellipsis_);
        const auto clusters = core::splitDisplayClusters(rendered);
        int x = box_.x_min;
        for (const auto& c : clusters) {
            if (c.width == 0) continue;
            const int w = static_cast<int>(c.width);
            if (x + w - 1 > box_.x_max) break;
            screen.PixelAt(x, y).character = std::string(c.bytes);
            if (w == 2) screen.PixelAt(x + 1, y).character.clear();
            x += w;
        }
    }

   private:
    std::string text_;
    std::string ellipsis_;
};

}  // namespace

std::string formatChrome(std::string_view text, const Theme& theme) {
    std::string out(text);
    if (theme.unicodeGlyphs()) return out;
    // Degrade ONLY known UI chrome tokens; never transliterate domain strings
    // (device names, identifiers, paths, or CJK/accented characters).
    replaceAll(out, "── ", "-- ");
    replaceAll(out, " ──", " --");
    replaceAll(out, " — ", " -- ");
    replaceAll(out, " · ", " - ");
    replaceAll(out, " → ", " -> ");
    // Preserve 3-column alignment when a 1-col ellipsis is followed by 2 padding
    // spaces (e.g. ModulesVM pending signature cell "…   ").
    replaceAll(out, "…  ", "...");
    replaceAll(out, "…", "...");
    return out;
}

ftxui::Element elidedText(std::string text, const Theme& theme) {
    return std::make_shared<ElidedText>(flattenControlChars(std::move(text)),
                                        std::string(theme.ellipsis()));
}

}  // namespace devmgr::tui::render
