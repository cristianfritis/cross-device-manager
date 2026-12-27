## Context

Visual, keyboard, and container verification across all four tabs (`Devices`, `Modules`, `Updates`, `Snapshots`) revealed five structural defects across `app/`, `gui/`, `tui/`, and `test/design/`:

1. **Flat-string detail serialization and broken GUI colon parsing:** `DeviceDetailVM::lines()`, `ModulesVM::detailLines()`, `UpdatesVM::detailLines()`, and `SnapshotsVM::detailLines()` return pre-padded `std::vector<std::string>`. Four duplicated `MainWindow::update*DetailPane()` methods split each line on `line.find(':')`, corrupting `VID:PID:` (`"VID"` / `"PID: ..."`) and signed-driver lines (`"* usbhid v1.0 — signed"` / `"Build key"`). All four GUI `QTreeWidget`s also set `NoSelection`, blocking keyboard row selection and contextual copy.
2. **Irrecoverable TUI detail truncation and incomplete focus routing:** `tui/src/views/detail_pane.cpp` passes every line to `render::elidedText` with no wrapping, scrolling, or focus. At `80x24` (~32 interior columns × ~15 rows), long paths, hardware IDs, and device names clip permanently. In `tui/src/tui_app.cpp`, single-letter verbs only guard against `filterInput->Focused()`, `Event::Escape` exits the app when no modal/filter/diagnostics panel is open, and `snapshotsLayout` nests `{filter, menu, detail}` in a flat `Horizontal` container instead of `Horizontal({Vertical({filter, menu}), detail})`. Devices Driver + `i=diag` already occupies 79/80 legend columns (Snapshots + `i=diag` occupies 76/80), leaving no budget for extra legend shortcuts.
3. **Two independent causes of TUI row movement and broken cell-width math:** Selected rows shift horizontally due to (a) FTXUI `Menu` focus scrolling and prefix/gutter drift (reproducing even on 8-char `acpi_tad` → `> ad`/`> tad`), and (b) the 150 ms `revealTicker` thread mandated by `Bounded reveal of overflowing selected names`, which forced `test/design/assertions.py::_without_focused_row` to skip focused rows. Meanwhile, `ElidedText::Render` assumes 1 `Utf8ToGlyphs` entry = 1 column, `ModulesVM::displayWidth` counts UTF-8 lead bytes, and `UpdatesVM`/`SnapshotsVM` use `std::snprintf("%-30.30s")` raw byte truncation—breaking CJK wide characters, combining diacritics, and multi-byte UTF-8.
4. **Cramped GUI layout and mismatched TUI availability source:** All four GUI availability banners sit inside narrow left splitter columns (`Updates` and `Snapshots` hand-duplicate `makeAvailabilityBanner()`), splitters default to collapsible with no per-tab initial sizing, and `tui_app.cpp::refreshDaemonNote()` reads `snapshotsVm.availabilityNotes()` for `Devices` and `Modules`, masking `devmgrd` health when `Snapshots` is unsupported.
5. **Conflated TUI color and glyph capabilities:** `Theme` collapses color and character set into one 3-state `ColorMode { Full, Mono, Plain }`, clamping Unicode glyphs to `Full` while keeping Unicode box borders in `Mono`. It cannot represent `TERM=linux` (`Ansi16 + Ascii`), would break `NO_COLOR` byte-parity if `Full` defaulted to Unicode, and raw UTF-8 chrome (`──`, `—`, `·`, `…`, `→`) leaks from `core/`/`app/` into `--ascii` mode.

### Accounted Local Uncommitted Work (Preserved, Not Duplicated)
Seven files in the working tree already contain Modules alignment work:
- `app/include/devmgr/app/modules_vm.hpp` (`ModulesVM::kNameCols = 28`)
- `app/src/modules_vm.cpp` (`padTo(m.name, ModulesVM::kNameCols)`, `kSignedCols = 20`, aligned `columnHeader()`)
- `tests/unit/test_modules_vm.cpp` (`LongNamesStayInTheirColumnWithoutChangingModuleIdentity`)
- `tui/src/views/modules_view.hpp` & `tui/src/views/modules_view.cpp` (`renderModuleRow(...)` reserving cursor + criticality columns for both header and rows)
- `tui/tests/test_modules_view_render.cpp` (`HeaderAndRowsReserveTheSameCursorAndCriticalityColumns`)
- `tui/src/tui_app.cpp` (uses `views::renderModuleRow` and currently limits `revealLabel` to `kNameCols`)

P0 builds directly on these files—preserving `kNameCols`, `renderModuleRow`, and the tests, upgrading `displayWidth`/`padTo` to real terminal cell width, and removing only the `revealLabel` call once `revealTicker` is retired.

## Goals / Non-Goals

**Goals:**
- Deliver three independently revertible stages (`P0` → `P1` → `P2`) that keep `ctest`, `clang-format-18`, `clang-tidy`, and `test/design` green after every stage.
- Provide one shared, toolkit-free typed detail model (`DetailDocument` / `DetailSection` / `DetailRow`) across all four ViewModels with deterministic legacy `lines()`/`detailLines()` projections.
- Guarantee display-cell-width accuracy for ASCII, UTF-8, CJK wide characters, combining marks, and malformed UTF-8 across `core/`, `app/`, and `tui/`.
- Eliminate TUI horizontal row movement, add keyboard-recoverable wrapped/scrollable details under a pure 3-way focus router (`Modal > Filter > Detail > List > Global`), and retire `revealTicker` via an explicit OpenSpec delta only after full detail recovery is in place.
- Improve GUI native hierarchy (grouped details, per-tab non-collapsible splitters, full-width non-dismissible per-tab availability banners, exact `Copy device identity` = `device.nativeId`, `Copy value`/`Ctrl+C`) while keeping compact single-line list rows in V1 and strict `docs/DESIGN.md` native discipline.
- Decouple TUI `ColorCapability` (`Ansi16` / `None`) from `GlyphCapability` (`Unicode` / `Ascii`), centralize UI chrome glyphs without transliterating domain data, preserve `--self-test` stdout compatibility, and fix `refreshDaemonNote()` daemon-vs-feature attribution.

**Non-Goals:**
- Two-line GUI Devices list rows (explicitly deferred to a future evidence-backed change).
- TUI clipboard / OSC52 integration.
- Decorative cards, card grids, colored resting pills, frameless window chrome, global QSS themes, gradients, per-property borders, Nerd Font/PUA icons, or emoji.
- Unbacked features: `Export`, `Settings` (including `QSettings` splitter persistence), `View System Logs`, `Explore in Sysfs`, `Blacklist Module`, `Verify Integrity`, or dismissible degraded banners (preserving Updates' legitimate `Dismiss Request`).
- Daemon, D-Bus, CLI, JSON schema, or protocol changes; TUI on Windows; single-pane TUI switching mode.

## Decisions

### D1: Shared Typed Detail Model (`DetailDocument`) with Deterministic Legacy Projection (P0)
- **Choice:** Add a toolkit-free header in `app/` (e.g., `app/include/devmgr/app/detail_document.hpp`) defining:
  - `enum class DetailRowKind { KeyValue, Prose, ListItem, Warning };`
  - `struct DetailRow { std::string label; std::string value; DetailRowKind kind; bool monospace = false; std::optional<std::string> copyValue; };`
  - `struct DetailSection { std::string title; std::vector<DetailRow> rows; };` (empty `title` omits a section heading; empty sections are omitted entirely per `docs/DESIGN.md` §5.2)
  - `struct DetailDocument { std::optional<std::string> emptyMessage; std::vector<DetailSection> sections; };`
- Expose `detailDocument(...)` on `DeviceDetailVM`, `ModulesVM`, `UpdatesVM`, and `SnapshotsVM`. Implement legacy `lines()` / `detailLines()` as pure projections over `DetailDocument` so there is one source of truth and zero drift with existing tests or CLI callers.
- Ensure Devices' Driver view parent-context suffix (when applicable) and full canonical name are both recoverable in the detail document without altering the canonical `Name` value or adding platform-specific labels.
- **Alternative rejected:** Parsing `line.find(':')` in Qt or adding structured output only to `DeviceDetailVM`—the first already corrupts `VID:PID:` and signed-driver rows, and the second permanently forks the four tabs into two detail architectures.

### D2: Unified Display-Cell-Width Primitive Across `core/`, `app/`, and `tui/` (P0)
- **Choice:** Introduce one dependency-free UTF-8 grapheme/cell-width utility in `core/` (e.g., `core/include/devmgr/core/terminal_width.hpp` + `.cpp`) implementing standard East Asian Width / combining-mark `wcwidth` rules plus safe invalid-UTF-8 byte handling (treating ill-formed bytes as single replacement-width cells without throwing or looping). Provide pure helpers for:
  - `displayWidth(std::string_view)` (exact terminal cells)
  - `truncateToWidth(std::string_view, std::size_t maxCols, std::string_view ellipsis)` (never slices mid-codepoint or places a width-2 glyph in 1 remaining column)
  - `padToWidth(std::string_view, std::size_t cols, std::string_view ellipsis)`
  - `wrapToWidth(std::string_view, std::size_t maxCols)` (for TUI detail wrapping)
- Route `ModulesVM::padTo`/`displayWidth`, `UpdatesVM::formatRow`, `SnapshotsVM::formatRow`, and `tui/src/render_util.cpp` (`ElidedText::Render`, properly advancing `x` by glyph cell width and clearing continuation cells for width-2 glyphs) through this single primitive.
- **Alternative rejected:** Using `ftxui::string_width` inside `app/` (violates `docs/DESIGN.md` §13 toolkit independence) or keeping `snprintf("%-Ns")` (slices UTF-8 mid-codepoint and breaks CJK/combining alignment).

### D3: Stationary TUI Rows, Focus Routing, Wrapped/Scrollable Detail Recovery, and `revealTicker` Retirement (P0)
- **Choice:**
  1. **Row stability:** Remove FTXUI horizontal focus-scroll on list menus (`Menu` entries render strictly bounded by `ElidedText` without FTXUI shifting `x`), centralize gutter prefix math (`[cursor:2][status?:2][badge?:2][body]`) extending the existing `renderModuleRow` pattern to `Devices`, `Updates` (fixing the 1-space vs 2-space header drift), and `Snapshots`, and add `devicesLeftPaneWidth(int cols)` alongside `wideLeftPaneWidth(int cols)` in `pane_layout.hpp` so dual-pane remains legible from `80x24` upward.
  2. **Wrapped/scrollable detail recovery:** Rewrite `tui/src/views/detail_pane.cpp` to render `DetailDocument` into wrapped lines inside `yframe` + `vscroll_indicator` with an explicit non-color scroll/overflow indicator when lines exceed viewport height. Use **width-adaptive layout**: stacked muted `Label:` above full-width wrapped `value` when interior width `< 48` columns (e.g., 32 columns at `80x24`), and aligned `Label:  value` with hanging-indent continuation when interior width `>= 48` columns (`120x32`). Bound `Snapshots` `previewLines` and `guidanceLines` to pane width.
  3. **Pure 3-way focus router:** Extend `tui/src/key_routing.hpp` with `enum class PaneFocus { Filter, List, Detail }` and strict precedence `Modal > Filter > Detail > List > Global`:
     - `Tab` cycles focus (`List <-> Detail`, leaving `Filter` out of `Tab` or exiting cleanly without trap; `Shift+Tab` reverses).
     - `Esc` from `Detail` returns focus to `List` (never exits the app from `Detail`).
     - While `Detail` owns focus: `Up`/`Down`/`PgUp`/`PgDn`/`Home`/`End` scroll the detail viewport; list-only single-letter mutation/view verbs (`v`, `e`, `U`, `B`, `l`, `u`, `s`, `d`, `h`, `x`) do not fire; `m`, `q`, `i` (when diagnosable), and `/` behave predictably per spec.
     - Scroll offset and cached `DetailDocument` reset strictly on stable selection identity change (`DeviceId`, module name, update candidate ID, snapshot ID—replacing raw index caching on Updates and Snapshots).
     - Fix `snapshotsLayout` in `tui/src/tui_app.cpp` to `Horizontal({Vertical({snapshotFilterInput, snapshotsMenu}), snapshotsDetail})`.
  4. **Sequenced `revealTicker` retirement:** Only *after* keyboard detail recovery and stationary row rendering pass render and input tests, remove the 150 ms `revealTicker` background thread, `revealRunning`/`revealTick`, `revealWindow`/`revealMaxOffset`/`revealOffset`, and the temporary `revealLabel` call in `modulesMenuOpt` (preserving `views::renderModuleRow` and `ModulesVM::kNameCols`). Retire `_without_focused_row()` in `test/design/assertions.py` only once full captures including focused rows prove deterministic.
- **Alternative rejected:** Keeping `revealTicker` (retains background thread, teardown race, and non-deterministic focused rows) or adding a new legend shortcut token at `80x24` (Devices Driver + `i=diag` is already 79/80 cols, so any new token triggers Step-5 dropping).

### D4: Native GUI Hierarchy, Per-Tab Splitters, Full-Width Banners, and Contextual Copy (P1)
- **Choice:**
  1. **Compact single-line list rows (V1):** Keep `DeviceListModel`'s compact single-line rows and `Qt::DisplayRole` / `Qt::AccessibleTextRole` / `GuiR6Parity` untouched. Defer optional 2-line Devices rows to a later change backed by visual evidence.
  2. **Structured grouped detail renderer:** Replace all four `update*DetailPane()` colon-splitting loops with one shared `renderDetailDocument(QTreeWidget&, const DetailDocument&)` helper. Render section headings as calm, bold, non-selectable top-level separator/header rows (or clean non-collapsible grouped rows preserving flat accessibility readability without decorative cards or borders around every property), monospace font (`QFontDatabase::FixedFont`) on `row.monospace` values, `SingleSelection` on all four detail trees (non-selectable on headers/empty state), and store raw `copyValue` on a dedicated `Qt::UserRole` so copying never reads formatted/elided text.
  3. **Per-tab non-collapsible splitters:** Configure all four `QSplitter`s via one helper with `setChildrenCollapsible(false)`, logical minimum pane widths that preserve usability at `800x520` and `200%` scale, and one-shot `showEvent`-guarded initial `setSizes()`: ~35/65 on `Devices`, and font-metric-derived wider list panes on `Modules`, `Updates`, and `Snapshots` (preserving manual resizing, with zero `QSettings` persistence).
  4. **Full-width non-dismissible per-tab availability banners:** Consolidate Updates and Snapshots onto `MainWindow::makeAvailabilityBanner()` and hoist each tab's banner row + diagnostic disclosure above that tab's `QSplitter` inside its top-level `QVBoxLayout`. Keep `bannerLabel` and `detailsButton` as direct siblings (`check_severity_role`), style using native `QPalette` roles + bold weight + severity glyph (no hardcoded RGB tints that break High Contrast), keep non-dismissible while the condition holds (Updates' `Dismiss Request` remains separate), and insert `detailsButton` into each tab's explicit `setTabOrder` ahead of filter/list.
  5. **Availability source fix (`refreshDaemonNote`):** Update `tui/src/tui_app.cpp` so `Devices` and `Modules` obtain daemon health from the shared `Devmgrd` backend status source (via `BackendStatusVM` / `DeviceListVM::availabilityNotes()`) instead of `snapshotsVm.availabilityNotes()`. Add unit/fixture tests with healthy `devmgrd` + unsupported `Snapshots` proving `Devices`/`Modules` show no spurious daemon warning and guarded mutations stay properly governed.
  6. **Read-only contextual copy actions:**
     - `Copy device identity` on `Devices` list context menu (and detail context menu when a device is selected): copies exact `device.nativeId` (Linux canonical syspath or Windows instance ID, matching JSON `identity`) via `QGuiApplication::clipboard()->setText(...)`. Zero labels, quotes, trailing newline, parent suffix, diagnostics, or fallback to `DeviceId.value`; disabled/no-op with zero clipboard change when selection is absent, header, or feedback row.
     - `Copy value` + `Ctrl+C` (`Qt::WidgetShortcut`) across all four GUI detail trees when a real detail row with `copyValue` is selected (disabled/no-op on section headers or empty-state rows). Neither copy verb is ever added to `toolbar_`. If opaque `DeviceId.value` is exposed separately, it must use a distinct label (e.g., `Copy device ID`).
- **Alternative rejected:** Moving a single global banner above `QTabWidget` (conflates `fwupd`/`dkms` on Updates with `devmgrd` on Devices/Modules/Snapshots and breaks per-tab `MainWindow` test accessors); hardcoding uniform 35/65 splitters across all four tabs (starves 65–68 char tabular rows on Modules/Updates/Snapshots).

### D5: Orthogonal Terminal Capabilities & Centralized Chrome Glyphs (P2)
- **Choice:**
  1. **Orthogonal `Theme` axes:** Replace single-axis coupling with:
     - `enum class ColorCapability { Ansi16, None };`
     - `enum class GlyphCapability { Unicode, Ascii };`
     - Pure `Theme::classify(const TerminalEnv&, const CliFlags&) -> TerminalResolution { ColorCapability color; GlyphCapability glyphs; std::string reason; }` (taking an explicit env struct for deterministic unit testing; `Theme::resolve(...)` reads actual env once at startup).
  2. **Deterministic resolution matrix:**
     - `--ascii`: `ColorCapability::None` + `GlyphCapability::Ascii` (always wins, preserving existing `--ascii` contract).
     - `TERM=dumb`: `ColorCapability::None` + `GlyphCapability::Ascii`.
     - `NO_COLOR` (non-empty) or `--no-color`: sets `ColorCapability::None` **only**; does **not** alter `GlyphCapability`, guaranteeing byte-identical visible text between colored and `NO_COLOR` captures within the same glyph tier and focus.
     - `TERM=linux`: `GlyphCapability::Ascii` + `ColorCapability::Ansi16` (unless `NO_COLOR`/`--no-color` forces `None`).
     - Non-UTF-8 locale (`LC_ALL` > `LC_CTYPE` > `LANG`, checked case-insensitively for `UTF-8` / `UTF8`) or non-interactive environment: `GlyphCapability::Ascii`.
     - Default `GlyphCapability::Unicode`: ONLY when interactive + UTF-8 locale + `TERM` / terminal metadata matches a conservative documented allowlist of known graphical terminals (e.g., `xterm-kitty`, `alacritty`, `foot`, `foot-extra`, `wezterm`, `xterm-ghostty`, or `xterm-256color`/`xterm-direct` paired with recognized local graphical env markers such as `KONSOLE_VERSION`, `VTE_VERSION`, `KITTY_WINDOW_ID`, `ALACRITTY_WINDOW_ID`, `WEZTERM_PANE`, `GHOSTTY_RESOURCES_DIR`, `WT_SESSION`, `TERM_PROGRAM` in `{Apple_Terminal, iTerm.app, WezTerm, ghostty, vscode, foot, alacritty, konsole}`), and **not** claiming font support solely from `SSH_CONNECTION`/`SSH_TTY`, `tmux`, or `screen` (`TERM` starting with `tmux` or `screen` defaults to `Ascii` unless `--unicode` is passed on a UTF-8 locale!).
     - `--unicode`: opts into `GlyphCapability::Unicode` when compatible (UTF-8 locale, not `--ascii`, not `TERM=dumb`, not `TERM=linux`), allowing users in `tmux`, `screen`, SSH, or unrecognized UTF-8 graphical terminals to opt in explicitly.
     - Zero Nerd Font / Private Use Area (PUA) icons or emoji anywhere in `Theme`.
  3. **Centralized UI chrome punctuation & symbols:** All UI chrome (`groupRule`, `emDash`, `midDot`, `ellipsis`, `arrow`, box borders, cursor, status glyphs, criticality badges) flows through `Theme` helpers (`Unicode` vs `Ascii` sets). Keep `core/` and `app/` structured/token-based where TUI renders chrome so ASCII mode emits zero non-ASCII UI chrome while hardware names, IDs, paths, and domain strings are **never** transliterated.
  4. **Stdout stability:** `devmgr-tui --self-test` stdout retains its exact existing contract (`self-test rows: N`, etc.) consumed by VM smoke scripts (`test/vm/acceptance.sh`). Terminal capability resolution reasons are written only to explicit debug logging (`spdlog::debug`) or `stderr` when diagnostics are requested—never to stdout.
  5. **Docs & Harness sync:** Update `docs/DESIGN.md` (§3, §3.2, §4.1, §8) to document mandatory dual-pane `80x24+` and orthogonal capabilities. Update `test/design/capture.py` and `assertions.py` to test `Ansi16`/`None` × `Unicode`/`Ascii` (passing `--unicode` or `--ascii` cleanly in tmux as needed so both tiers are exercised deterministically), TUI long-value detail recovery, `800x520`/`80x24` parity, sub-minimum resize recovery, and focused-row completeness without weakening assertions.

## Risks / Trade-offs

- **[Risk] `tmux` in `test/design` defaults to `Ascii` under the conservative allowlist** → Mitigation: In `test/design/capture.py`, explicitly run both default/ASCII tmux captures and `--unicode` tmux captures (with `LC_ALL=C.UTF-8`), plus `NO_COLOR=1` paired against each tier so `check_color_independence` verifies byte-identical text in both `Ascii` and `Unicode` tiers.
- **[Risk] Existing unit tests (`test_main_window.cpp`, `test_detail_pane_render.cpp`, `test_selection_render.cpp`, `test_theme.cpp`) pin old flat `topLevelItem(0)` rows, single-line detail elision, `revealWindow`, or 3-state `Theme::classify`** → Mitigation: Stage P0/P1/P2 with additive compatibility projections (`lines()`/`detailLines()`), update only the specific tests whose contracts intentionally changed per the OpenSpec deltas, and never weaken assertions.
- **[Risk] Wrapping + section headers inside a 32×15 TUI detail box at `80x24` could clip bottom sections if scrolling is undiscoverable** → Mitigation: Use narrow stacked `Label:` / `value` layout (`< 48` cols) to maximize characters per line, render a non-color scroll/more indicator (`vscroll_indicator` + top/bottom cue) whenever lines exceed viewport height, and clearly distinguish active pane focus on the border/title without relying on color alone.
- **[Risk] High-Contrast palette regression if banner or section headings reuse hardcoded RGB values or low-contrast `Disabled` text** → Mitigation: Use native `QPalette` roles (`Window`, `WindowText`, `Base`, `Text`, `Mid`, `Highlight`, `HighlightedText`) verified across light, dark, and high-contrast themes on Linux Breeze and Windows native GUI.
- **[Risk] Removing `_without_focused_row()` before FTXUI focus-scroll and `revealTicker` are both fixed would cause flaky CI failures** → Mitigation: Gate `_without_focused_row()` removal strictly behind deterministic focused-row verification across `120x32`, `100x28`, and `80x24` in P0.

## Migration Plan

Execute as three sequential, independently revertible commits/PR slices, each passing `cmake --build`, `ctest`, container `clang-format-18`, `clang-tidy`, and `test/design`:

1. **Stage P0 (Core/App/TUI Legibility & Recovery):** Capture before-baseline screenshots/metrics → add `DetailDocument` across all 4 VMs (with `lines()` projection) + `core` cell-width utility → fix `UpdatesVM`/`SnapshotsVM`/`ModulesVM` (building on existing uncommitted Modules diff) and `ElidedText` width math → implement 3-way focus router, wrapped/scrollable TUI detail pane, `snapshotsLayout` fix, stable-ID detail caches → verify full keyboard detail recovery → retire `revealTicker` and remove `_without_focused_row()` once focused rows are deterministic.
2. **Stage P1 (Native GUI Hierarchy, Banners, Splitters, Copy & Availability Fix):** Replace GUI `find(':')` parsers with shared `DetailDocument` renderer → consolidate and hoist full-width non-dismissible per-tab availability banners with native `QPalette` and updated tab order → configure per-tab non-collapsible splitters (~35/65 Devices; wider font-metric tabular tabs) → add `Copy device identity` (`device.nativeId`) and `Copy value`/`Ctrl+C` across all 4 detail trees → fix TUI `refreshDaemonNote()` + add healthy-daemon/unsupported-Snapshots fixtures → finish cross-tab TUI gutter/header alignment.
3. **Stage P2 (Orthogonal Capabilities, Centralized Chrome & Final Verification):** Split `Theme` into `ColorCapability` × `GlyphCapability` with conservative allowlist + `--unicode`/`--ascii`/`NO_COLOR`/`TERM=linux`/`TERM=dumb` matrix → centralize TUI chrome glyphs without data transliteration → keep `--self-test` stdout unchanged (diagnostics to stderr/debug) → update `docs/DESIGN.md` → expand `test/design` harness and capture comparable before/after screenshots across Linux Breeze, Windows native GUI, and TUI modes.

**Rollback:** Each stage is self-contained. Reverting P2 restores ASCII-default opt-in without affecting P0/P1 legibility or GUI hierarchy; runtime `--ascii` remains an immediate escape hatch. Reverting P1 keeps P0 typed details and TUI recovery intact.

## Open Questions

None blocking proposal validation. Platform-specific visual sign-off (Windows native GUI 100/125/200% + light/dark/high-contrast and Breeze desktop themes) remains a documented manual acceptance step alongside automated CI gates.
