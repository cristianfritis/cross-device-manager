#include "tui/src/views/pane_layout.hpp"

#include <algorithm>  // std::clamp

namespace devmgr::tui::views {
namespace {

// What the wide views ask for when the terminal can afford it (the pass-1/2
// constant).
constexpr int kPreferredWideLeftPane = 72;
// The list pane's own frame, which sits between the two panes' contents.
constexpr int kSplitBorders = 2;
// Floor for the detail pane, borders included: below this it cannot render a
// `Risk:` line, a sysfs path or a signer without eliding it to nothing.
constexpr int kMinDetailPane = 34;
// Floor for the list pane — the Devices pane width, so 80 columns lands on the
// 44/34 split that tab already ships.
constexpr int kMinWideLeftPane = 44;
constexpr int kMinDevicesLeftPane = 44;
constexpr int kPreferredDevicesLeftPane = 54;
constexpr int kDevicesLeftPercent = 45;
constexpr int kPercentBase = 100;

}  // namespace

int wideLeftPaneWidth(int cols) {
    return std::clamp(cols - kSplitBorders - kMinDetailPane, kMinWideLeftPane,
                      kPreferredWideLeftPane);
}

int devicesLeftPaneWidth(int cols) {
    // Allocate ~45% of terminal width on larger screens, clamped between 44
    // (the 80x24 floor) and 54 (so the detail pane keeps >=64 cols at 120x32).
    const int target = (cols * kDevicesLeftPercent) / kPercentBase;
    const int maxByDetailFloor =
        std::max(kMinDevicesLeftPane, cols - kSplitBorders - kMinDetailPane);
    return std::clamp(target, kMinDevicesLeftPane,
                      std::min(kPreferredDevicesLeftPane, maxByDetailFloor));
}

}  // namespace devmgr::tui::views
