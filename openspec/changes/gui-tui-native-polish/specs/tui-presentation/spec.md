## REMOVED Requirements

### Requirement: Bounded reveal of overflowing selected names
**Reason**: The 150 ms background `revealTicker` thread caused horizontal movement of selected rows and non-deterministic terminal captures (`_without_focused_row`), while offering incomplete tail inspection compared to the detail pane.
**Migration**: Retire `revealTicker` and horizontal list-row sliding only after P0 delivers stationary list rows and keyboard-recoverable complete selected names, Driver parent-context suffixes, and full detail values in the wrapped, vertically scrollable detail pane.

## MODIFIED Requirements

### Requirement: Semantic 16-color theme
The TUI SHALL render all status color through a single theme layer mapping docs/DESIGN.md §4.1 roles to 16-color ANSI via FTXUI decorators only when `ColorCapability::Ansi16` is active: accent→cyan (with inverted video for selection/focus), nominal→green with the dim attribute, success→green, warning→yellow, danger→red, information→blue, muted→dim. When `ColorCapability::None` is active, color decorators SHALL be identity functions. The TUI SHALL NOT emit hand-written ANSI escape sequences, true-color, or 256-color output, and SHALL NOT color decoratively (no per-metric color, colored header blocks, gauges, or graphs).

#### Scenario: Roles map to ANSI colors
- **WHEN** a view renders a nominal, success, warning, danger, information, or accent signal with `ColorCapability::Ansi16`
- **THEN** the emitted element uses the corresponding 16-color ANSI decorator from the theme, not a hard-coded color or escape string

#### Scenario: Nominal is green plus dim
- **WHEN** a view renders a nominal signal with `ColorCapability::Ansi16`
- **THEN** the emitted element carries both the green foreground and the dim attribute, distinguishing it from success (green without dim) and from muted (dim without a hue)

#### Scenario: No decorative color
- **WHEN** any TUI element carries color
- **THEN** the color expresses a §4.1 semantic role for that element's state, and neutral values render in default terminal foreground

### Requirement: Color capability degradation
The TUI SHALL decouple color capability (`ColorCapability::Ansi16` or `ColorCapability::None`) from glyph capability (`GlyphCapability::Unicode` or `GlyphCapability::Ascii`) and resolve both deterministically at startup from CLI flags (`--ascii`, `--no-color`, `--unicode`) and environment (`NO_COLOR`, `TERM`, locale `LC_ALL`/`LC_CTYPE`/`LANG`, and a conservative documented graphical-terminal allowlist).

- `NO_COLOR` (present and non-empty) and `--no-color` SHALL disable color ONLY (`ColorCapability::None`) and SHALL NOT change the resolved `GlyphCapability`, so visible text stays byte-identical between colored and non-colored renders for the same glyph tier and focus.
- `TERM=linux` SHALL resolve `GlyphCapability::Ascii` with `ColorCapability::Ansi16` (unless `NO_COLOR` or `--no-color` disables color).
- `TERM=dumb` SHALL resolve `ColorCapability::None` and `GlyphCapability::Ascii`.
- `--ascii` SHALL retain its existing behavior of `ColorCapability::None` and `GlyphCapability::Ascii` and SHALL override all other glyph and color settings.
- `GlyphCapability::Unicode` SHALL be the default ONLY in an interactive terminal with a UTF-8 locale and a terminal matching the conservative documented allowlist; unknown terminals, non-UTF-8 locales, SSH sessions, `tmux`, and `screen` SHALL NOT be treated as proof of Unicode font support and SHALL fall back to `GlyphCapability::Ascii` by default.
- `--unicode` SHALL opt into `GlyphCapability::Unicode` where compatible with the locale and terminal (UTF-8 locale and neither `--ascii`, `TERM=dumb`, nor `TERM=linux`).

#### Scenario: NO_COLOR disables color without changing glyph tier
- **WHEN** the TUI runs with `NO_COLOR=1` or `--no-color` in an environment resolved to `Unicode` or `Ascii`
- **THEN** no color decorators are applied, the resolved `GlyphCapability` is unchanged, and the rendered visible text is byte-identical to the colored render for the same glyph tier and focus

#### Scenario: TERM=linux uses ANSI16 with ASCII chrome
- **WHEN** the TUI starts with `TERM=linux` and without `NO_COLOR`, `--no-color`, or `--ascii`
- **THEN** `ColorCapability::Ansi16` and `GlyphCapability::Ascii` are active, emitting 16-color semantic styling with ASCII borders, chrome punctuation, and status glyphs

#### Scenario: TERM=dumb and --ascii force no color and ASCII
- **WHEN** the TUI starts with `TERM=dumb` or `--ascii` (even alongside `--unicode` or a recognized graphical terminal)
- **THEN** `ColorCapability::None` and `GlyphCapability::Ascii` are active

#### Scenario: Unrecognized terminal, non-UTF-8 locale, SSH, tmux, and screen fall back to ASCII by default
- **WHEN** the TUI starts without `--unicode` in a non-UTF-8 locale, an unknown `TERM`, or under SSH/`tmux`/`screen` without allowlist proof
- **THEN** `GlyphCapability::Ascii` is selected by default

#### Scenario: Explicit --unicode opts in where compatible
- **WHEN** the TUI starts with `--unicode` in a UTF-8 locale on `tmux`, `screen`, SSH, or another compatible terminal (not `TERM=dumb`, not `TERM=linux`, and not `--ascii`)
- **THEN** `GlyphCapability::Unicode` is selected; and **WHEN** `--unicode` is passed with a non-UTF-8 locale, `TERM=linux`, `TERM=dumb`, or `--ascii`, `GlyphCapability::Ascii` remains active

### Requirement: Status glyph policy
The TUI SHALL centralize all UI chrome punctuation, borders, and status symbols in the theme/chrome layer with two deterministic sets: standard Unicode (`GlyphCapability::Unicode`, box drawing plus standard symbols, with zero Nerd Font/PUA icons and zero emoji) and pure ASCII (`GlyphCapability::Ascii`: `+` enabled, `-` disabled, `?` unavailable, `!` unsigned, plus ASCII borders and ASCII separators/ellipses/headings). Every glyph SHALL accompany existing text; no state is conveyed by glyph or color alone. ASCII mode SHALL degrade UI chrome only and SHALL NOT transliterate or alter actual device names, identifiers, paths, or domain values.

#### Scenario: Unicode chrome uses standard symbols only
- **WHEN** the TUI renders in `GlyphCapability::Unicode`
- **THEN** UI borders, separators, and status glyphs use standard Unicode symbols with no Private Use Area (PUA), Nerd Font, or emoji codepoints, and every status glyph accompanies its textual state word

#### Scenario: ASCII mode emits pure ASCII UI chrome while preserving domain data verbatim
- **WHEN** the TUI renders in `GlyphCapability::Ascii` with a device whose canonical name or identifier contains non-ASCII UTF-8 characters
- **THEN** all UI borders, headings, separators, ellipses, and status glyphs are pure ASCII, while the device's name and identifier render verbatim without transliteration

### Requirement: Canonical device names
The system SHALL display a canonical vendor+product device name, produced by `core::displayDeviceName(...)` from fields the daemon already provides (no bundled hardware database, no frontend parsing of identifiers), as the primary device label in both the TUI and the GUI; the raw bus address and VID:PID SHALL be shown as secondary muted text; the device detail SHALL present `Name:` (canonical), `Address:`, `VID:PID:`, and `Id:` rows; where no canonical name resolves, the system SHALL fall back to the raw identifier without error. Only in Driver, a qualifying USB child row SHALL append the parent-name context from the shared device-views rule; the canonical name and detail fields SHALL NOT be changed, and Bus labels SHALL remain unchanged.

#### Scenario: Device with a canonical name
- **WHEN** a device resolves to a vendor+product name
- **THEN** the list primary label and the detail `Name:` show that name and the raw id appears only as secondary muted text

#### Scenario: Device without a canonical name
- **WHEN** no canonical name resolves
- **THEN** the raw identifier is shown as the label and no error is raised

#### Scenario: GUI and TUI detail parity
- **WHEN** the same device is selected in the GUI and the TUI
- **THEN** both surfaces show the identical canonical name from the same VM/core field

#### Scenario: Long canonical name recovers in the detail pane without list shifting
- **WHEN** a selected device's canonical name or Driver parent-context suffix overflows the list region
- **THEN** the list row remains stationary with right-elision and the complete name and parent context are recoverable in the detail pane via keyboard

#### Scenario: Parent context is list-only and view-specific
- **WHEN** a qualifying USB child is displayed in Driver and then Bus
- **THEN** only the Driver row includes the Driver parent suffix, and both detail renders keep the original canonical name

### Requirement: Master-detail split keeps both panes legible
The TUI SHALL keep both the collection pane and the detail pane visible at `80x24` and above (reconciling `docs/DESIGN.md` §3.2; there is no single-pane switching layout). The width of the collection pane SHALL be derived from the terminal width by pure functions for both Devices and wide tabular tabs, taking its preferred width when space affords both and yielding width to the detail pane rather than starving it on narrow terminals. Where a narrow terminal clips a collection row, every dropped column and full detail value SHALL remain recoverable in the adjacent detail pane via wrapping and vertical scrolling.

#### Scenario: Detail pane is readable and recoverable at 80x24
- **WHEN** any tab with long device names, sysfs paths, hardware IDs, or release notes renders at `80x24`
- **THEN** both the collection pane and detail pane render side by side, the collection pane keeps leading columns stationary, and the detail pane exposes the complete values via wrapping and keyboard scrolling

#### Scenario: Preferred width when the terminal affords it
- **WHEN** the terminal is wide enough for both the collection pane's preferred width and the detail pane's minimum
- **THEN** the collection pane renders at its preferred width and the detail pane takes the remainder

### Requirement: Fixed-screen render test coverage
The TUI SHALL have automated render tests in `tui/tests/`, wired into ctest, covering: orthogonal `ColorCapability` (`Ansi16`/`None`) × `GlyphCapability` (`Unicode`/`Ascii`) resolution and rendering; each view rendered to fixed `ftxui::Screen` sizes `120x32`, `100x28`, and `80x24` plus sub-minimum resize recovery with no row exceeding screen width and no out-of-bounds writes; CJK wide characters, combining diacritics, long UTF-8, and invalid UTF-8 cell-width accuracy; stationary focused/selected rows and column/header alignment; 3-way focus routing (`Modal > Filter > Detail > List > Global`) and wrapped/scrollable detail recovery; and the states matrix (empty, loading, prompt, confirmation, refusal, failure, degraded daemon, unsupported snapshots with healthy daemon). Format and clang-tidy gates SHALL cover `tui/src` and `tui/tests`.

#### Scenario: Width safety across all tested sizes and Unicode classes
- **WHEN** render tests execute at `120x32`, `100x28`, and `80x24` with ASCII, CJK, combining marks, and long values across all four capability combinations
- **THEN** no rendered row exceeds screen width, no content writes outside screen bounds, and wide/combining characters do not shift borders or adjacent columns

#### Scenario: Color-only degradation proves text identity
- **WHEN** a view renders with `ColorCapability::Ansi16` vs `ColorCapability::None` under the same `GlyphCapability` and focus
- **THEN** the rendered visible text is byte-identical across every row including the focused row

### Requirement: Availability notes are identifiable without color
A degraded backend SHALL be identifiable without color by its status glyph (`?` in `Ascii`, its paired Unicode symbol in `Unicode`) together with the translated sentence on the same screen, with the semantic color role additive only. No availability state SHALL depend on color to be recognized.

#### Scenario: Degraded backend with ColorCapability::None
- **WHEN** a view renders with a degraded backend under `ColorCapability::None` at `120x32`, `100x28`, and `80x24`
- **THEN** the availability glyph and the translated sentence are both present, and the visible text is byte-identical to `ColorCapability::Ansi16` for the same `GlyphCapability`

#### Scenario: Ascii glyph mode keeps the same sentence wording
- **WHEN** the same degraded backend renders in `GlyphCapability::Ascii` vs `GlyphCapability::Unicode`
- **THEN** the translated sentence wording is identical and only UI chrome glyphs and borders differ

## ADDED Requirements

### Requirement: Keyboard-driven detail recovery and pane focus routing
The TUI SHALL render structured `DetailDocument` sections in the detail pane with cell-width-aware wrapping and bounded vertical scrolling (`yframe` + `vscroll_indicator` + non-color overflow indicator) instead of single-line elision, without introducing card-like sub-boxes. At narrow detail interior widths (such as `80x24`), key/value rows SHALL stack the muted label above the full-width wrapped value; at wider widths, rows SHALL render aligned `Label:  value` with hanging indentation.

Focus and key dispatch SHALL follow a pure explicit state machine with precedence `Modal > Filter > Detail > List > Global`. `Tab` SHALL cycle focus between collection list and detail pane with distinct non-color focus framing while keeping the list selection visible. Pressing `Escape` while `Detail` owns focus SHALL return focus to `List` and SHALL NOT exit the application. While `Filter` or `Detail` owns focus, view-scoped single-key commands SHALL NOT intercept literal filter input or trigger list mutations. Detail scroll offset and cached detail content SHALL reset on stable selection identity change across all four tabs. The `Snapshots` tab SHALL nest its filter input and list vertically beside the detail pane identically to `Devices` and `Modules`. All four tabs SHALL retain one legend line and one status line within 80 columns.

#### Scenario: Narrow detail pane recovers full values via stacking and vertical scroll
- **WHEN** a device with an 86-character name and deep sysfs path is selected at `80x24` and the user presses `Tab` to focus the detail pane and scrolls with arrow or page keys
- **THEN** every character of the name, Driver parent context, path, and hardware ID is readable without horizontal truncation, no border is corrupted, and the legend and status bar each remain one line

#### Scenario: Escape from detail pane returns to list instead of quitting
- **WHEN** the detail pane owns focus and the user presses `Escape`
- **THEN** focus returns to the active tab's collection list and the TUI stays running

#### Scenario: Filter input and detail focus isolate single-key commands
- **WHEN** the user types literal command characters while `Filter` owns focus, or presses list-only verbs while `Detail` owns focus
- **THEN** `Filter` receives literal text without firing commands, and `Detail` scrolls without invoking unintended device/module/snapshot mutations

#### Scenario: Snapshots left-arrow does not jump into filter
- **WHEN** the `Snapshots` list owns focus and the user navigates horizontally or cycles focus with `Tab`
- **THEN** `Snapshots` follows the same `Horizontal({Vertical({filter, menu}), detail})` focus structure as `Devices` and `Modules`

### Requirement: Stationary aligned collection rows
Collection rows and column headers across all four TUI tabs SHALL remain horizontally stationary on selection and focus: neither FTXUI focus scrolling nor background tickers SHALL shift short names (such as `acpi_tad`) or long names horizontally. Every tab's rows and column headers SHALL share one consistent slot gutter (`cursor`, optional `status`, optional `badge`) so headers, unselected rows, selected rows, badged rows, and unbadged rows align to the exact terminal column. Existing `Modules` column alignment (`ModulesVM::kNameCols` and `renderModuleRow`) SHALL be preserved and extended consistently across `Updates`, `Devices`, and `Snapshots`.

#### Scenario: Short and long selected rows stay stationary
- **WHEN** a short row (`acpi_tad`) or an overflowing row is selected and focused at `120x32`, `100x28`, and `80x24`
- **THEN** the leading prefix and text start at the exact same column as unselected rows and do not shift horizontally over time

#### Scenario: Column headers align with badged and unbadged rows
- **WHEN** `Modules` or `Updates` renders with column headers and both badged and unbadged rows
- **THEN** every column header begins at the exact display column of its corresponding data column

### Requirement: Terminal cell-width accuracy
All TUI text measurement, truncation, padding, and wrapping SHALL compute terminal display columns rather than UTF-8 byte lengths or raw glyph counts, properly handling width-2 CJK characters (including trailing continuation cells), width-0 combining marks, multi-byte UTF-8, and invalid byte sequences without mid-codepoint slicing or out-of-bounds screen writes.

#### Scenario: CJK and combining marks align without overflowing pane borders
- **WHEN** a device or module row or detail value contains fullwidth CJK characters, combining diacritics, or malformed UTF-8 bytes at `80x24`
- **THEN** truncation and wrapping stop on valid grapheme/cell boundaries within the pane width and leave all surrounding borders intact

### Requirement: Stdout compatibility for diagnostic capability reporting
`devmgr-tui --self-test` SHALL preserve its existing stdout output contract consumed by VM smoke and acceptance scripts. Terminal capability classification diagnostics (resolved color/glyph capability and winning rule) SHALL be emitted only to explicit debug logging or `stderr` and SHALL NOT alter `--self-test` stdout.

#### Scenario: Self-test stdout stays machine-compatible
- **WHEN** `devmgr-tui --self-test` runs under any terminal capability environment
- **THEN** standard output preserves the existing `self-test` line format with no extra capability diagnostic lines interleaved into stdout
