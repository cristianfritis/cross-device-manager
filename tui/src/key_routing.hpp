#pragma once
#include <cstdint>

#include <ftxui/component/event.hpp>  // ftxui::Event

namespace devmgr::tui::nav {

// Active focus owner within the current tab (tui-presentation spec).
// Strict precedence: Modal > Filter > Detail > List > Global.
enum class PaneFocus : std::uint8_t { Filter, List, Detail };

// Pure 3-way focus-routing outcome.
enum class FocusKeyAction : std::uint8_t {
    ModalHandled,       // active modal swallows/handles input
    PassToFilter,       // character/nav event goes to the focused filter Input
    FilterToList,       // Return in filter -> focus list keeping filter text
    ClearFilterToList,  // Escape in filter -> clear filter and focus list
    FocusDetail,        // Tab / Shift+Tab from List -> focus detail pane
    FocusList,          // Tab / Shift+Tab / Escape from Detail -> focus list (never quit)
    DetailScrollUp,     // Up while Detail owns focus
    DetailScrollDown,   // Down while Detail owns focus
    DetailPageUp,       // PageUp while Detail owns focus
    DetailPageDown,     // PageDown while Detail owns focus
    DetailScrollHome,   // Home while Detail owns focus
    DetailScrollEnd,    // End while Detail owns focus
    SwallowInDetail,    // list-only single-letter verb ignored while Detail owns focus
    DispatchCommand,    // global or list-scoped command proceeds normally
};

// What the shell does with a key while the active tab's filter Input owns focus
// (K4). Retained as the focused-filter core used by routeFocusKey().
enum class FilterKeyAction : std::uint8_t {
    NotFiltering,      // the filter is not focused → the shell proceeds to commands
    PassToInput,       // the Input consumes it (character/backspace/arrow/mouse)
    HandBackToList,    // Return → focus the list, keep the filter text
    ClearAndHandBack,  // Escape → clear the filter and focus the list
};

inline FilterKeyAction routeFilterKey(bool filterFocused, const ftxui::Event& event) {
    if (!filterFocused) return FilterKeyAction::NotFiltering;
    if (event == ftxui::Event::Return) return FilterKeyAction::HandBackToList;
    if (event == ftxui::Event::Escape) return FilterKeyAction::ClearAndHandBack;
    return FilterKeyAction::PassToInput;
}

// Single-letter verbs that operate on the collection list / selected list row
// and must NOT fire while the detail pane owns keyboard focus.
inline bool isListOnlyCommandKey(const ftxui::Event& event) {
    if (!event.is_character() || event.character().size() != 1) return false;
    switch (event.character()[0]) {
        case 'v':
        case 'e':
        case 'U':
        case 'B':
        case 'l':
        case 'u':
        case 's':
        case 'd':
        case 'h':
        case 'x':
            return true;
        default:
            return false;
    }
}

inline FocusKeyAction routeDetailKey(const ftxui::Event& event) {
    if (event == ftxui::Event::Escape || event == ftxui::Event::Tab ||
        event == ftxui::Event::TabReverse) {
        return FocusKeyAction::FocusList;
    }
    if (event == ftxui::Event::ArrowUp) return FocusKeyAction::DetailScrollUp;
    if (event == ftxui::Event::ArrowDown) return FocusKeyAction::DetailScrollDown;
    if (event == ftxui::Event::PageUp) return FocusKeyAction::DetailPageUp;
    if (event == ftxui::Event::PageDown) return FocusKeyAction::DetailPageDown;
    if (event == ftxui::Event::Home) return FocusKeyAction::DetailScrollHome;
    if (event == ftxui::Event::End) return FocusKeyAction::DetailScrollEnd;
    if (isListOnlyCommandKey(event)) return FocusKeyAction::SwallowInDetail;
    return FocusKeyAction::DispatchCommand;
}

// Pure 3-way focus router with strict precedence:
// Modal > Filter > Detail > List > Global.
inline FocusKeyAction routeFocusKey(bool modalOpen, PaneFocus focus, const ftxui::Event& event) {
    if (modalOpen) return FocusKeyAction::ModalHandled;
    if (focus == PaneFocus::Filter) {
        switch (routeFilterKey(true, event)) {
            case FilterKeyAction::HandBackToList:
                return FocusKeyAction::FilterToList;
            case FilterKeyAction::ClearAndHandBack:
                return FocusKeyAction::ClearFilterToList;
            case FilterKeyAction::PassToInput:
            case FilterKeyAction::NotFiltering:
                return FocusKeyAction::PassToFilter;
        }
    }
    if (focus == PaneFocus::Detail) return routeDetailKey(event);
    if (event == ftxui::Event::Tab || event == ftxui::Event::TabReverse) {
        return FocusKeyAction::FocusDetail;
    }
    return FocusKeyAction::DispatchCommand;
}

// Pure decision for the Devices-only 'v' view toggle (tui-presentation spec).
inline bool shouldToggleDeviceView(int activeTab, bool listFocused, const ftxui::Event& event) {
    return activeTab == 0 && listFocused && event == ftxui::Event::Character('v');
}

}  // namespace devmgr::tui::nav
