#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace devmgr::app {

// Semantic kind of a single row inside a DetailDocument.
// Toolkit-free so both Qt Widgets and FTXUI render directly from structured
// fields without parsing flat text on ':'.
enum class DetailRowKind : std::uint8_t {
    KeyValue,  // labeled property: label + value
    Prose,     // unlabeled informational sentence
    ListItem,  // structured list entry (e.g. driver candidate, firmware release)
    Warning,   // elevated risk, health, or reboot warning
};

struct DetailRow {
    std::string label;
    std::string value;
    DetailRowKind kind = DetailRowKind::KeyValue;
    bool monospace = false;
    std::optional<std::string> copyValue;
};

struct DetailSection {
    // Sentence-case heading; empty omits a heading row.
    std::string title;
    std::vector<DetailRow> rows;
    // Advisory hint for collapsible tree frontends (e.g. Advanced & identifiers
    // starts collapsed in Qt while remaining immediately expandable and copyable).
    bool collapsedByDefault = false;
};

struct DetailDocument {
    // Set when nothing is selected; sections stays empty in that case.
    std::optional<std::string> emptyMessage;
    // Optional prominent object title and concise status/category badges shown
    // at the top of the detail pane on both GUI and TUI.
    std::optional<std::string> headerTitle;
    std::vector<std::string> headerBadges;
    std::vector<DetailSection> sections;

    [[nodiscard]] bool empty() const { return emptyMessage.has_value() || sections.empty(); }
};

}  // namespace devmgr::app
