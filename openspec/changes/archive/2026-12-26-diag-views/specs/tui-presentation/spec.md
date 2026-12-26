## MODIFIED Requirements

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

#### Scenario: Long canonical name
- **WHEN** the canonical name overflows the list region
- **THEN** it feeds the bounded reveal rather than wrapping or overflowing

#### Scenario: Parent context is list-only and view-specific
- **WHEN** a qualifying USB child is displayed in Driver and then Bus
- **THEN** only the Driver row includes ` — <parent canonical name>`, and both detail renders keep the original canonical name

### Requirement: Legend advertises only keys with a target
A view's shortcut legend SHALL list a key only when that key has something to act on. A key whose object does not exist at all — `d=dismiss` on Updates while no dismissible request exists — SHALL be omitted from the legend and SHALL remain a no-op if pressed.

A key that has a target but would be refused by a guard SHALL stay listed: the refusal is information the user is entitled to discover, and it SHALL be explained on the shared status line when the key is pressed, never by removing the key. The gate SHALL read a ViewModel fact the view already receives, so `Render()` gains no new work and no new input.

Omitting a key SHALL NOT change the legend's degradation order or its guarantee that the first entry and the last two survive abridgement.

Devices SHALL advertise `v=view` in its existing single legend, including at the minimum supported terminal size; other tabs SHALL NOT advertise this Devices key. Use a brief spelling for existing longer entries if needed to fit; preserve the existing keys and degradation guarantees.

#### Scenario: Dismiss is unlisted with no request
- **WHEN** the Updates view renders with no dismissible request
- **THEN** the legend does not contain `d=dismiss`, and the remaining keys render in their normal order

#### Scenario: Dismiss appears with a request
- **WHEN** the Updates view renders with a dismissible request
- **THEN** the legend contains `d=dismiss`

#### Scenario: A refusable key stays discoverable
- **WHEN** a view renders a selection whose verb a guard would refuse
- **THEN** that verb's key is still listed and pressing it reports the guard's reason on the status line

#### Scenario: Gating holds at every tested size
- **WHEN** the Updates view renders at 120x32, 100x28 and 80x24, with and without a dismissible request
- **THEN** the legend's key set matches the request's presence at each size, no rendered row exceeds the screen width, and `q=quit` remains present

#### Scenario: Devices view key remains discoverable at minimum size
- **WHEN** Devices renders at 80x24 in Bus or Driver, with or without the diagnostics key
- **THEN** `v=view`, the existing reachable shortcuts and `q=quit` fit in the one existing legend; no other tab advertises `v=view`

## ADDED Requirements

### Requirement: Device view switching respects keyboard focus
On Devices, `v` SHALL switch Bus → Driver → Bus only while the list owns focus, preserving the current filter and visible selected identity according to the collection rule. The Devices title SHALL show `Devices · Bus view` or `Devices · Driver view` on the existing legend line. While the filter owns focus, `v` SHALL type literal text into the filter; pressing it outside Devices SHALL NOT switch views. Rendering SHALL remain pure.

#### Scenario: Switching views is list-only
- **WHEN** a user presses `v` twice with the Devices list focused, types `v` with the filter focused, or presses `v` on another tab outside a text input
- **THEN** the first interaction cycles views and updates the title and rows, the second appends literal `v` without changing views, and the last leaves the Devices view choice unchanged
