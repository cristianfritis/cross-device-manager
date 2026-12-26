# device-views Specification

## Purpose

Shared read-only device search, Bus and Driver grouping, USB parent context,
collection feedback/selection semantics, and native GUI/TUI parity for the
Devices inventory view.

## Requirements

### Requirement: Device search uses shared inventory facts
GUI, TUI and CLI SHALL share pure matching and grouping over the platform inventory snapshot without acquiring new data or requiring a privileged channel. Search SHALL remain an incremental case-insensitive substring match, preserving the previous matching text built from canonical name, raw name, `VID:PID` and bus enum name. It SHALL also match hardware ID, bound driver and platform identity, and the eligible, resolved generic USB parent's canonical name for its USB children, in both views. Missing facts SHALL add no placeholder search terms. Search SHALL NOT depend on the rendered label or group heading.

#### Scenario: Old and new search facts work on every surface
- **WHEN** a user enters a case-varied substring of an existing name, `VID:PID` or bus, of a Linux modalias, driver or sysfs path, or of a Windows hardware ID or instance ID
- **THEN** each available surface finds the same matching device identities for the same view and snapshot; changing views does not discard the filter

#### Scenario: Parent name finds its USB children in both views
- **WHEN** an eligible USB parent's canonical name matches the filter
- **THEN** both views find its USB child, Bus also shows the parent, and Driver omits the parent when a child is visible; an unrelated PCI child does not inherit parent-name search text

### Requirement: Bus labels remain unchanged
Bus SHALL be the non-persistent default for Devices. Bus SHALL retain its existing output bytes for device and group labels, order by bus (PCI, USB, Platform, Virtio, Other), use existing canonical-name row ordering, emit no empty group, and apply no parent omission or suffix. In either view the row SHALL append `  (<identity>)` only when the shared display identity is nonempty. The canonical name remains unchanged in details and independent of the list-only suffix. Existing Bus label tests and snapshots SHALL remain unchanged.

#### Scenario: Existing Bus rows are preserved
- **WHEN** a user starts a session, or switches back to Bus, with a USB parent, a child whose canonical name differs, and a device with empty display identity
- **THEN** the parent and child have their existing Bus labels and order, the child has no parent suffix, and the empty identity adds no parentheses or spaces

### Requirement: Driver view preserves diagnostic context for USB
A generic USB parent SHALL qualify for omission only when it is a USB device bound to `usb` or `usbccgp` (ASCII case-insensitive) and at least one distinct enumerated device points to it directly in the full snapshot. Missing, self and cyclic links SHALL NOT establish the relationship. Driver SHALL omit eligible parents in an unfiltered view. With a nonempty filter it SHALL retain an eligible parent only when the parent's own fields match and no directly linked child both matches and is visible. Visibility SHALL account for the same rule on nested parents. Retain legitimate childless devices, including deauthorized devices whose interfaces are absent. In Driver only, a visible USB child of an omitted eligible parent SHALL append ` — <parent canonical name>` before any identity suffix if its canonical name differs from its parent's.

#### Scenario: Driver shows the interface instead of its generic parent
- **WHEN** Driver is unfiltered and a generic parent (Linux `usb` or Windows `usbccgp`) has an enumerated USB child with a different canonical name
- **THEN** the parent row is absent, the child appears under its own driver (or the unbound group), and its list label carries the parent suffix while the detail name stays canonical

#### Scenario: A direct parent-only query retains the parent
- **WHEN** a nonempty filter matches only the parent's own modalias rather than any visible child
- **THEN** Bus shows the parent with its unchanged label, Driver shows the parent under its driver, and neither surface reports no match; a filter matching neither a visible child nor the parent reports no visible match

#### Scenario: Omission and suffix are bounded by known relationships
- **WHEN** grouping a childless generic USB device, a deauthorized device without interfaces, a child with an unresolved parent, a PCI child, or a USB child that has the parent's canonical name
- **THEN** neither childless device is omitted, and none of the three child cases gains a parent suffix

### Requirement: Driver group identity and order
Each exact, nonempty bound driver value SHALL have its own group with its verbatim heading and existing canonical-name row order. Named groups SHALL be sorted by ASCII-case-folded name with original bytes as the tie-breaker. Absent and present-empty driver values SHALL share one separate, final group headed `No driver`. A real driver named `No driver` SHALL retain its own distinct group. Empty groups SHALL NOT be displayed.

#### Scenario: Case ties and label collisions remain deterministic
- **WHEN** matching devices report `Alpha`, `alpha`, `No driver`, an absent driver, and a present-empty driver
- **THEN** the named groups appear as `Alpha`, `alpha`, `No driver` in that order, and the last group, also headed `No driver`, contains only the absent and present-empty devices

### Requirement: Collection feedback and selection
GUI and TUI SHALL render common collection state and wording from the ViewModel. For a nonempty inventory and nonempty filter with no visible device rows after grouping, they SHALL show `No devices match "<text>"` and a discoverable way to clear the filter. With a completed empty snapshot and no degraded overlay, `(no devices)` SHALL take precedence, even with a filter. When the overlay is degraded, keep the existing shared availability note: it replaces the empty-inventory assertion for an empty snapshot and coexists with readable results or a no-match message for a nonempty readable snapshot. Loading, unavailable enumeration and refresh failure SHALL keep their existing explanatory state and preserve usable cached data. Group headings and feedback SHALL be nonselectable; the message SHALL be distinguishable from a group heading and carry no device id, name, status, criticality, glyph or device action. Switching views, filtering and refresh SHALL keep the selected `DeviceId` when visible. If a selected device disappears, choose a nearby available device row; with none, expose no selection and the existing no-selection detail.

#### Scenario: Empty inventory takes precedence over a filter
- **WHEN** a completed inventory is empty, with or without a filter
- **THEN** GUI and TUI show `(no devices)` when the overlay is not degraded; when it is degraded, they show the availability note without a synthetic no-match or empty-inventory row

#### Scenario: No-match feedback is accessible and not actionable
- **WHEN** a readable, nonempty inventory has no visible match for a long filter, including under a degraded daemon overlay and at minimum supported size
- **THEN** the collection shows one bounded message row, Qt exposes its full text to accessibility APIs and the complete filter remains keyboard-reachable and editable; no device is selected or actionable, the no-selection detail stays visible, and the degraded note, if any, remains visible

#### Scenario: Selection follows the device, not the row number
- **WHEN** a filter, view switch or refresh moves a selected visible device to another group or row
- **THEN** its id and detail remain selected; if the selected device is instead omitted or filtered out, selection falls back to a real visible device if one exists and never to a header or message

### Requirement: Native collection controls preserve parity
The GUI SHALL expose a native `View` combo labelled accessibly as `Device view`, with `Bus` and `Driver` choices in tab order filter → view combo → list → detail. The active view SHALL be visible in GUI and TUI. For a fixed snapshot, view and filter, GUI and TUI SHALL receive the same complete ordered headings and row labels from the shared model; CLI grouped output SHALL preserve those groups, their order and labels, with its existing CLI-specific row columns. Native geometry, bounded elision, and existing semantic decorations SHALL remain independent of the shared model.

#### Scenario: Keyboard changes the view without losing the collection workflow
- **WHEN** a user tabs from the GUI filter, chooses `Driver` in the combo, then continues through the page
- **THEN** focus is visible on the combo, then list, then detail, without a trap; the combo reports `Driver` with accessible name `Device view` and the list shows Driver rows without changing the filter

#### Scenario: Model parity and bounded visible evidence
- **WHEN** the same USB fixture is rendered in Driver on both native frontends, including at their minimum sizes in both healthy and degraded postures
- **THEN** the models agree on complete group and label text, and the running frontends show the Driver state, the `usbhid` header and a shared fixture row probe without altering existing Bus snapshots

### Requirement: USB interface verification fixture
The design-harness fixture check SHALL preserve all prior checks and the exact set-of-names comparison, adding `Fixture HID Interface` to the expected set. It SHALL verify the identity, driver and parent from existing flat `devices list --json` fields, without requiring a device count or changing the serializer.

#### Scenario: The new interface maps to a distinct public record
- **WHEN** the design-harness determinism check reads the fixture through flat CLI JSON
- **THEN** the exact mapped-name set includes `Fixture HID Interface` and all prior names; the interface has a distinct identity `/sys/devices/pci0000:00/0000:00:14.0/usb1/1-1/1-1:1.0`, driver `usbhid` and a `parent` equal to the `id` of `Fixture Root Hub`
