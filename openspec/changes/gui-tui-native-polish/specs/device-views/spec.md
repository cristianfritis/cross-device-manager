## MODIFIED Requirements

### Requirement: Native collection controls preserve parity
The GUI SHALL expose a native `View` combo labelled accessibly as `Device view`, with `Bus` and `Driver` choices in tab order (after any visible full-width availability `Details` disclosure) filter → view combo → list → detail. The GUI Devices list SHALL retain compact native single-line rows in V1 (deferring optional two-line metadata rows to a later evidence-backed change), preserving identity-based selection across refreshes and exact `DisplayRole` / `AccessibleTextRole` parity with the ViewModel. The active view SHALL be visible in GUI and TUI. For a fixed snapshot, view and filter, GUI and TUI SHALL receive the same complete ordered headings and row labels from the shared model, and both detail panes SHALL consume the shared typed `DetailDocument` without frontend colon parsing; CLI grouped output SHALL preserve those groups, their order and labels, with its existing CLI-specific row columns. Contextual `Copy device identity` in GUI SHALL copy verbatim `device.nativeId` (matching CLI JSON `identity`), never `DeviceId.value` or decorated list labels. Native geometry, bounded elision, and existing semantic decorations SHALL remain independent of the shared model.

#### Scenario: Keyboard changes the view without losing the collection workflow
- **WHEN** a user tabs from the GUI filter, chooses `Driver` in the combo, then continues through the page
- **THEN** focus is visible on the combo, then list, then detail, without a trap; the combo reports `Driver` with accessible name `Device view` and the list shows compact single-line Driver rows without changing the filter

#### Scenario: Model parity and bounded visible evidence
- **WHEN** the same USB fixture is rendered in Driver on both native frontends, including at their minimum sizes in both healthy and degraded postures
- **THEN** the models agree on complete group and label text, both detail panes render identical structured fields from `DetailDocument`, and the running frontends show the Driver state, the `usbhid` header, and a shared fixture row probe without altering existing Bus snapshots

#### Scenario: Copy device identity matches flat JSON identity verbatim
- **WHEN** the user triggers `Copy device identity` on a selected device in Bus or Driver view
- **THEN** the clipboard contains exact `device.nativeId` (equal to CLI flat JSON `identity`), with no label, quotes, newline, Driver parent suffix, or fallback to `DeviceId.value`
