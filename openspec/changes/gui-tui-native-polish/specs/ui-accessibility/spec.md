## MODIFIED Requirements

### Requirement: Keyboard-only operation
Every user flow in both UIs (navigation, filtering, all verbs, confirmations, detail inspection, and GUI read-only copy) SHALL be completable with the keyboard alone. The GUI SHALL have a coherent tab order (including full-width availability diagnostic disclosures before filter/list) and shortcuts for tab switching, primary verbs, and detail `Ctrl+C` copy. In the TUI, focus routing SHALL follow `Modal > Filter > Detail > List > Global`, where `Tab` cycles focus between list and detail panes, `Escape` returns `Detail` focus to `List` without exiting the application, and view hotkeys cover all views without intercepting literal filter input.

#### Scenario: Restore without a pointer
- **WHEN** a user operates the GUI with keyboard only
- **THEN** they can reach the Snapshots tab, select a snapshot, open the restore preview, and confirm or cancel without a mouse

#### Scenario: Inspect long TUI detail and return to list with keyboard only
- **WHEN** a TUI user selects a device with a long sysfs path at `80x24`, presses `Tab` to enter the detail pane, scrolls through the wrapped values, and presses `Escape`
- **THEN** the user reads every character of the detail fields and returns focus to the list without exiting the application

#### Scenario: Copy detail value in GUI with keyboard only
- **WHEN** a GUI user tabs into any tab's detail view, selects a real value row with arrow keys, and presses `Ctrl+C`
- **THEN** the exact raw ViewModel value is copied to the clipboard without requiring a pointer

### Requirement: Layout minimums and long-value handling
Both UIs SHALL remain usable at a defined minimum size (GUI `800x520` logical pixels at 100/125/200% scale; TUI `80x24` with both list and detail panes visible, degrading gracefully below `80x24` and recovering cleanly on resize). Long values (device names, Driver parent suffixes, snapshot reasons, file paths, hardware IDs) SHALL elide cleanly in stationary list rows without data loss — the complete value SHALL always be reachable in the detail surface on both GUI and TUI (via wrapping and vertical scrolling in TUI, and native wrap/scroll/copy in GUI).

That rule governs DATA rows, whose full value the detail surface holds. It SHALL NOT be applied to an explanatory row that stands in place of a list — the shared unavailability sentence a view shows when its backend is unimplemented, which no detail surface repeats. Such a row SHALL be rendered in full, wrapping within the width available to it, and SHALL NOT require horizontal scrolling or elision to be read. A surface that elides or clips that sentence has not stated why the view is empty; it has only claimed to.

#### Scenario: Long reason and path survive elision on both surfaces
- **WHEN** a snapshot reason, device name, or sysfs path exceeds the list row width at `800x520` (GUI) or `80x24` (TUI)
- **THEN** the list row elides it without shifting horizontally and the adjacent detail view exposes the complete text

#### Scenario: The unsupported sentence is readable without scrolling
- **WHEN** a view whose backend the platform does not implement renders its shared unavailability sentence in place of a list, in a column narrower than the sentence
- **THEN** the sentence wraps and is readable in full without horizontal scrolling, and it is neither elided nor clipped

#### Scenario: The wrapping exception does not reach data rows
- **WHEN** a data row in the same list exceeds the column width on a platform where the backend is implemented
- **THEN** that row still elides, and its full value is still reachable in the detail surface

### Requirement: Color independence
No state SHALL be conveyed by color alone in either UI. In the TUI, `NO_COLOR` and `--no-color` SHALL disable color only (`ColorCapability::None`) without changing the resolved glyph tier (`Unicode` or `Ascii`), so visible text stays byte-identical between colored and non-colored renders for the same glyph tier and focus. `TERM=linux` SHALL render `Ansi16` with `Ascii` chrome; `TERM=dumb` and `--ascii` SHALL render `None` with `Ascii` chrome. The GUI SHALL continue to pair color with text or iconography under light, dark, and high-contrast palettes. Where two states share a single role — including disabled and unknown devices, which both take muted — they SHALL remain distinguishable by glyph and state word in every color and glyph mode, so that sharing a role never costs a distinction.

#### Scenario: TUI without color loses no meaning and changes no text
- **WHEN** the TUI runs with `NO_COLOR=1` or `--no-color`
- **THEN** enabled/disabled/unavailable devices, signed/unsigned modules, and task outcomes remain distinguishable via glyphs and text, and visible text matches the colored render for the same glyph tier and focus

#### Scenario: States sharing a role stay distinct
- **WHEN** the Devices list renders a disabled device and an unknown device with `ColorCapability::Ansi16`, both carrying the muted role
- **THEN** they are told apart by their glyphs and by their state words, with no reliance on color

#### Scenario: Normal rows readable without color
- **WHEN** a view renders normal rows with `ColorCapability::None`, where the nominal role produces no color
- **THEN** the normal state is still identifiable from the row's glyph and state word alone

#### Scenario: Plain and Linux console terminals remain fully usable
- **WHEN** the TUI runs with `TERM=dumb`, `--ascii`, or `TERM=linux`
- **THEN** UI borders, chrome, and status indicators render in pure ASCII with all states, focus, and selection still identifiable

#### Scenario: Active tab identifiable without color
- **WHEN** the tab bar is rendered with `ColorCapability::None`
- **THEN** the active tab is identifiable by bold + a non-color marker, with no color dependence

#### Scenario: Essential module identifiable without color
- **WHEN** an essential module is selected with `ColorCapability::None`
- **THEN** it is identifiable by the marker glyph on its list row together with the criticality word in the detail pane on the same screen, with no color dependence
