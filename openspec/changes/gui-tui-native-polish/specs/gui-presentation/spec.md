## ADDED Requirements

### Requirement: Structured grouped detail presentation
All four GUI detail panes (`Devices`, `Modules`, `Updates`, `Snapshots`) SHALL render directly from the shared ViewModel `DetailDocument` (`DetailSection` / `DetailRow`) without splitting flat strings on `:` or parsing rendered text. Sections SHALL present visible, calm native headings (omitting empty sections and absent fields), fixed-width monospace font on technical values marked monospace by the ViewModel (paths, IDs, addresses, hardware IDs), and native selectable rows (`SingleSelection`, with section headers and empty-state rows non-selectable). The GUI SHALL NOT introduce decorative cards, card grids, colored resting-state pills, frameless window chrome, or a monolithic QSS theme.

#### Scenario: Values containing colons render intact in the correct column
- **WHEN** a device reporting `VID:PID` (`1022:151b`) and signed driver metadata (`usbhid`, `Build key`) is selected in the GUI
- **THEN** `VID:PID` appears as the field label with `1022:151b` as the value, driver details appear under the Driver section without splitting on embedded colons, and absent fields are omitted

#### Scenario: All four tabs use the shared structured detail renderer
- **WHEN** an item is selected on `Devices`, `Modules`, `Updates`, or `Snapshots`
- **THEN** the tab's detail view renders the ViewModel's typed sections and rows natively in light, dark, and high-contrast desktop palettes without decorative cards or resting color pills

### Requirement: Non-collapsible per-tab splitters
Each of the four GUI tabs SHALL host an adjustable, non-collapsible master-detail `QSplitter` (`setChildrenCollapsible(false)`) that preserves manual user resizing and keeps both panes usable at `1024x640` and `800x520` across 100%, 125%, and 200% display scaling on Linux (KDE Breeze) and Windows native themes. Initial splitter proportions SHALL fit each tab's content: `Devices` MAY initialize near `35/65`, while tabular tabs (`Modules`, `Updates`, `Snapshots`) SHALL initialize with a wider collection pane computed from actual font metrics and column requirements. Splitter geometry SHALL remain in-memory only (no persistent settings file).

#### Scenario: Devices and tabular tabs open with content-appropriate non-collapsible panes
- **WHEN** `MainWindow` opens at `1024x640` or `800x520`
- **THEN** `Devices` initializes near a 35/65 split, `Modules`/`Updates`/`Snapshots` allocate wider collection panes sized from font metrics so primary columns remain legible, neither pane can be collapsed to zero width, and manual splitter drags are preserved

### Requirement: Full-width non-dismissible availability banner
Each GUI tab that displays a backend availability note SHALL place its banner full-width above that tab's `QSplitter` using one shared native `QPalette` banner widget with an adjacent accessible diagnostic disclosure control (`Details`) in visual tab order ahead of the filter and list. The availability banner SHALL NOT be dismissible while its underlying condition holds. On `Updates`, the existing `Dismiss Request` control for dismissible firmware requests SHALL remain distinct and intact.

#### Scenario: Degraded banner spans the full tab width and cannot be dismissed
- **WHEN** `devmgrd` is unreachable or degraded and the user views `Devices`, `Modules`, or `Snapshots` at `1024x640` or `800x520`
- **THEN** the shared availability note renders full-width above the splitter in native palette roles (legible in light, dark, and high contrast), has no dismiss control, keeps its `Details` disclosure button as an accessible sibling reachable before the filter in tab order, and preserves the read-only list and detail panes below it

#### Scenario: Updates keeps Dismiss Request distinct from non-dismissible availability
- **WHEN** `Updates` shows both an availability note (such as absent DKMS) and a dismissible firmware request
- **THEN** the availability banner remains non-dismissible full-width above the splitter while `Dismiss Request` acts only on the firmware request

### Requirement: Read-only contextual copy actions
The GUI SHALL provide read-only contextual copy actions sourced strictly from typed ViewModel fields, never from formatted/elided widget text and never added to the main toolbar:
- `Copy device identity` on `Devices` SHALL copy verbatim `device.nativeId` (Linux canonical syspath or Windows native instance ID, matching CLI JSON `identity`) — with no labels, quotes, trailing newline, Driver parent suffix, diagnostics, or fallback to `DeviceId.value`. When no valid device is selected (empty list, header row, or feedback row), the action SHALL be disabled and SHALL NOT modify the clipboard.
- `Copy value` (and keyboard `Ctrl+C` scoped to the focused detail widget) SHALL copy the raw `copyValue` of the selected real detail row across all four GUI tabs (`Devices`, `Modules`, `Updates`, `Snapshots`), and SHALL be disabled/no-op on section headers or empty-state rows.
- If the opaque CLI `DeviceId` (`dev-...`) is offered as a copy action separately, it SHALL carry its own distinct label (never conflated with `Copy device identity`).

#### Scenario: Copy device identity copies verbatim nativeId only
- **WHEN** a user invokes `Copy device identity` on a selected USB child in Driver view (which displays a Driver parent suffix in the list)
- **THEN** the clipboard contains exact `device.nativeId` with no label, quotes, trailing newline, or parent suffix

#### Scenario: Invalid selection leaves clipboard unchanged
- **WHEN** no device is selected or a group header or no-match message row is focused and copy is attempted
- **THEN** `Copy device identity` is disabled and existing clipboard contents are untouched

#### Scenario: Copy value works with Ctrl+C across all four detail panes
- **WHEN** a user selects a real detail row (such as `VID:PID`, `Hardware ID`, `Module`, `Candidate`, or snapshot `Id`) in any of the four GUI tabs and triggers `Copy value` or presses `Ctrl+C`
- **THEN** the clipboard receives the exact raw ViewModel value and section header or empty-state rows cannot be copied
