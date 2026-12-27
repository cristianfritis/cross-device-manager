## MODIFIED Requirements

### Requirement: The TUI is read from a fixed-size terminal
The harness SHALL run `devmgr-tui` in a terminal pane of an exact declared size and read its rendered text back as bytes. It SHALL NOT introduce a driver for the TUI. Once P0 establishes stationary rows and retires `revealTicker`, the harness SHALL compare complete terminal captures including focused rows deterministically (without unconditionally dropping focused `>` rows) and SHALL test `Ansi16`/`None` × `Unicode`/`Ascii` capability combinations as well as sub-minimum resize recovery (`<80x24` back to `80x24`).

#### Scenario: Rendered text is captured verbatim including focused rows
- **WHEN** the harness inspects a TUI view across sizes and capability combinations
- **THEN** it captures the full pane text at the declared size, verifies focused and unfocused rows align without horizontal drift, and preserves `devmgr-tui` stderr diagnostics alongside the capture

#### Scenario: Colour is not required to carry meaning within a glyph tier
- **WHEN** the TUI is captured with `NO_COLOR=1` or `--no-color` paired against a colored capture in the same glyph tier (`Unicode` or `Ascii`) and focus
- **THEN** the complete visible text—including the focused row—is byte-identical to the colored capture, satisfying `docs/DESIGN.md` §10's rule that state is never communicated by colour alone

### Requirement: Backend posture is reproducible
The harness SHALL place the backends into a chosen availability state — all healthy, `devmgrd` unreachable, fwupd absent, DKMS missing, and (in automated test fixtures) healthy `devmgrd` with unsupported `Snapshots` — and SHALL do so by controlling the verification environment or test fixture without modifying product source for container postures.

Posture SHALL be produced without modifying product source. A requirement that cannot be verified without a new seam in `gui/`, `tui/`, `app/`, `core/`, or `platform/` SHALL be reported as an uncovered requirement for the container harness and verified in lower-tier unit/render fixtures, and SHALL NOT be made verifiable by adding a test-only branch to a shipped binary.

#### Scenario: A degraded state is requested
- **WHEN** the harness is asked for the `devmgrd` unreachable posture
- **THEN** the run reaches that state deterministically, independent of whether the host machine happens to be degraded

#### Scenario: Posture needs a product seam
- **WHEN** a posture (such as unsupported `Snapshots` with healthy `devmgrd` on Linux) cannot be produced from the container environment alone
- **THEN** the container harness leaves product source unchanged and automated unit/render fixtures verify that posture's banner text and guarded mutations

#### Scenario: The healthy posture is actually healthy
- **WHEN** the sweep runs the posture in which every backend is available
- **THEN** the surfaces show the firmware inventory that posture serves, and a run in which the service failed to start is reported as a fault rather than passing as a healthy result

#### Scenario: A posture does not leak into the next one
- **WHEN** more than one posture is swept in the same container
- **THEN** each posture's backends are released before the next begins, and a degraded run that can still reach a previous run's service fails

### Requirement: The device set is a fixture, not the host's
The harness SHALL enumerate a fixed device set that it supplies, and SHALL NOT depend on the devices of the machine it runs on. The fixture SHALL contain a device name long enough to elide in a list row and a device path deep enough to exercise long-path handling, so that those requirements are checked on every machine rather than only where such hardware happens to exist.

#### Scenario: The same devices everywhere
- **WHEN** the sweep runs on two different machines
- **THEN** both enumerate the same devices, and no device of either host appears

#### Scenario: A long value is elided in list rows and recoverable in full on both GUI and TUI
- **WHEN** a device name or deep path is too long for its list row at `120x32`, `100x28`, `80x24` (TUI) or `1024x640`, `800x520` (GUI)
- **THEN** the list row elides it cleanly and the detail surface exposes the complete value on **both** GUI and TUI (including via keyboard scrolling in TUI), per `docs/DESIGN.md` §10.1

#### Scenario: The fixture fails to apply
- **WHEN** the device fixture cannot be loaded and the host's own devices would be enumerated instead
- **THEN** the run reports a fault rather than sweeping the wrong device set

### Requirement: Every surface is checked at every declared size
The harness SHALL sweep the full cross product of view, size, and posture. It SHALL NOT report a size result derived from a single view.

TUI sizes SHALL be `120x32`, `100x28`, and `80x24`, matching `docs/DESIGN.md` §12.1. GUI window sizes SHALL be `1024x640` and `800x520`, matching §12.3 and the §10.1 minimum. Cross-surface parity and non-clipped primary-control geometry checks (including full-width availability banners, splitters, filter/view controls, and detail views) SHALL run at both `1024x640`/`120x32` and `800x520`/`80x24`.

#### Scenario: A second view overflows unnoticed
- **WHEN** two views both exceed the terminal width and only one is inspected
- **THEN** the sweep still fails on both, because every view is captured at every size

#### Scenario: Minimum window and terminal sizes verify parity and non-clipped controls
- **WHEN** the GUI is verified at `800x520` alongside the TUI at `80x24`
- **THEN** no primary control (toolbar, full-width banner, splitter panes, filter, view combo, list, detail tree) is clipped or missing from the accessibility tree, and cross-surface parity holds at both `1024x640`/`120x32` and `800x520`/`80x24`
