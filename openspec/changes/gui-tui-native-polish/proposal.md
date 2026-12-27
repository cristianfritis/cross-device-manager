## Why

Real visual and keyboard verification of the four-tab GUI and TUI exposed concrete usability defects: TUI detail values truncate irrecoverably at 80×24, selected list rows shift horizontally from both FTXUI focus scrolling and the 150 ms `revealTicker` thread, GUI detail panes split flat lines on the first `:` (corrupting `VID:PID:` and signed-driver lines), availability banners are cramped inside narrow left splitter panes (while the TUI borrows `snapshotsVm.availabilityNotes()` for daemon status), and terminal color and character-set capabilities are conflated in `Theme`. Fixing these in three independently revertible native polish stages makes both surfaces readable, predictable, and keyboard-complete without adding daemon, CLI, JSON, or decorative web chrome.

## What Changes

- **P0 — Typed details, display-width accuracy, row stability, focus routing, and detail recovery:**
  - Introduce a shared, toolkit-free `DetailDocument` / `DetailSection` / `DetailRow` model in `app/` across all four ViewModels (`Devices`, `Modules`, `Updates`, `Snapshots`) with deterministic legacy `lines()` / `detailLines()` compatibility projections.
  - Replace raw byte truncation (`snprintf`), UTF-8 lead-byte width counting, and 1-glyph-per-cell rendering with one display-cell-width utility safe for CJK wide glyphs, combining diacritics, long UTF-8, and invalid UTF-8 byte sequences.
  - Eliminate both independent causes of TUI horizontal row movement: fix FTXUI focus scrolling / gutter alignment across all tabs (preserving and building on the existing uncommitted `Modules` alignment changes) and **BREAKING (spec removal)** retire the 150 ms `revealTicker` horizontal marquee (`Bounded reveal of overflowing selected names`) once complete selected names, Driver parent-context suffixes, and detail values are keyboard-recoverable in the detail pane.
  - Replace TUI single-line detail elision with cell-width-aware wrapping and vertical scrolling (stacked `Label:` / `value` at narrow widths, aligned hanging indentation when wide), guarded by a pure 3-way focus router (`Modal > Filter > Detail > List > Global`, `Tab` focus cycling, `Esc` returning `Detail -> List` instead of exiting) while keeping dual-pane mandatory from `80x24` with one legend line and one status line.
  - Fix `Snapshots` TUI container nesting (`Horizontal({Vertical({filter, menu}), detail})`) and key detail/scroll caches on stable selection identity across all four tabs.
- **P1 — Native GUI hierarchy, availability banners, splitters, and copy ergonomics:**
  - Replace all four first-colon GUI detail parsers with one shared structured renderer over `DetailDocument`, presenting native grouped sections, visible headings, monospace technical values, and selectable/copyable rows (keeping compact native single-line list rows in V1; two-line GUI Devices rows are explicitly deferred).
  - Configure per-tab non-collapsible `QSplitter`s (~35/65 initial ratio on `Devices`; wider font-metric-derived list panes on `Modules`, `Updates`, and `Snapshots`) while preserving manual resizing.
  - Move each tab's non-dismissible availability banner full-width above its splitter using one shared native `QPalette` banner widget with accessible disclosure controls and updated tab order; fix TUI `refreshDaemonNote()` to read daemon health from the shared `Devmgrd` backend source rather than `snapshotsVm.availabilityNotes()`.
  - Add contextual read-only GUI copy actions: `Copy device identity` (copying exact `device.nativeId` — Linux canonical syspath or Windows instance ID, matching JSON `identity` — with no labels, quotes, newline, suffix, diagnostics, or fallback, and no clipboard mutation when selection is invalid) and `Copy value` / `Ctrl+C` for selected real detail values across all four GUI tabs.
- **P2 — Orthogonal terminal capabilities and centralized chrome glyphs:**
  - Decouple TUI color capability (`Ansi16` / `None`) from glyph capability (`Unicode` / `Ascii`) in `Theme`. `NO_COLOR` / `--no-color` disables color only (preserving byte-identical text within the same glyph tier and focus); `TERM=linux` renders `Ansi16 + Ascii`; `TERM=dumb` and `--ascii` render `None + Ascii`.
  - Default to standard Unicode only in interactive terminals with a UTF-8 locale and a conservative documented allowlist (SSH, `tmux`, and `screen` do not prove font support); retain `--unicode` explicit opt-in where locale and terminal are compatible; forbid Nerd Font/PUA icons and emoji.
  - Centralize TUI UI chrome punctuation and status symbols so ASCII mode emits no non-ASCII UI chrome while never transliterating actual device names, identifiers, paths, or domain data.
  - Preserve `--self-test` stdout format compatibility; route capability resolution diagnostics only to explicit debug logging or `stderr`.
  - Reconcile `docs/DESIGN.md` §3.2 (and §3/§8) with mandatory dual-pane `80x24+` and the orthogonal glyph contract; extend `test/design` assertions (retiring `_without_focused_row` once focused rows are deterministic, adding TUI full-detail recovery, `800x520`/`80x24` parity, glyph combinations, and healthy-daemon + unsupported-Snapshots coverage).

## Capabilities

### New Capabilities
<!-- None — all changes extend or revise existing capabilities. -->

### Modified Capabilities
- `tui-presentation`: Decouple color and glyph capabilities (`Ansi16`/`None` × `Unicode`/`Ascii`), revise Unicode default/fallback and `--self-test` stdout discipline, centralize chrome glyphs, add cell-width accuracy, stationary aligned rows, wrapped/scrollable keyboard detail recovery with 3-way focus routing, and remove `Bounded reveal of overflowing selected names`.
- `gui-presentation`: Add structured grouped detail presentation without colon parsing, per-tab non-collapsible splitters, full-width non-dismissible per-tab availability banners, and read-only contextual `Copy value` / `Copy device identity` (`device.nativeId`).
- `ui-accessibility`: Clarify keyboard-only detail inspection (`Tab` / `Esc` precedence), lossless full-value recovery in TUI details at `80x24+`, and color-only `NO_COLOR` independence within a glyph tier.
- `backend-availability`: Separate daemon health from per-feature availability so `Devices` and `Modules` never inherit an `unsupported` `Snapshots` note in place of `devmgrd` status.
- `device-views`: Lock compact single-line GUI list rows for V1, preserve identity-based selection and exact Bus/Driver parity over structured VM data, and specify `Copy device identity` as verbatim `device.nativeId`.
- `design-verification`: Extend TUI captures and assertions to cover full-detail recovery at `80x24+`, complete focused-row determinism (retiring `_without_focused_row`), `800x520`/`80x24` cross-surface parity, `Ansi16`/`None` × `Unicode`/`Ascii` combinations, and healthy-daemon + unsupported-Snapshots posture coverage.

## Impact

- **Affected layers:** `core/` (shared Unicode display-width helper and chrome-free structural helpers where needed), `app/` (typed `DetailDocument` across all 4 VMs + legacy `lines()` projections, `UpdatesVM`/`SnapshotsVM` stable selection IDs and cell-width formatting), `gui/` (`MainWindow` structured detail renderer, consolidated full-width banners, per-tab splitters, read-only copy actions, native Linux Breeze and Windows Qt6 verification), `tui/` (`Theme` orthogonal capability resolver, `key_routing.hpp` 3-way focus router, `detail_pane.cpp` wrapped/scrollable recovery, `render_util.cpp` cell-width accuracy, stationary rows and `revealTicker` removal, `snapshotsLayout` nesting, `refreshDaemonNote` fix), `docs/DESIGN.md`, and `test/design/`.
- **Unaffected (explicitly out of scope):** Daemon (`devmgrd`), D-Bus API, CLI commands and JSON schemas, TUI on Windows, TUI clipboard/OSC52, two-line GUI Devices rows (deferred), `Export`, `Settings`, `View System Logs`, `Explore in Sysfs`, `Blacklist Module`, `Verify Integrity`, and dismissible degraded banners (Updates' existing `Dismiss Request` remains intact).
- **Local baseline preserved:** Accounts for and preserves the seven uncommitted local `Modules` alignment files (`modules_vm.hpp`, `modules_vm.cpp`, `test_modules_vm.cpp`, `modules_view.hpp`, `modules_view.cpp`, `test_modules_view_render.cpp`, `tui_app.cpp`) without overwriting or duplicating them.
