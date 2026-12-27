## ADDED Requirements

### Requirement: Daemon health is independent of per-feature support
Both frontends SHALL distinguish shared daemon health (`devmgrd` healthy, unreachable, or degraded) from per-feature platform support (such as `Snapshots` unsupported). The TUI `Devices` and `Modules` views SHALL read daemon availability from the shared `Devmgrd` status source (not from `snapshotsVm.availabilityNotes()`), so that an unsupported `Snapshots` capability on a healthy-daemon host NEVER masks actual daemon health, emits a false daemon warning on `Devices` or `Modules`, or mis-gates guarded mutations.

#### Scenario: Healthy daemon with unsupported Snapshots keeps Devices and Modules clean
- **WHEN** `devmgrd` is reachable and healthy while `Snapshots` is reported unsupported
- **THEN** `Devices` and `Modules` show no daemon unavailability banner, their guarded mutations remain properly enabled/refused per guard rules, and only `Snapshots` displays the unsupported snapshots sentence at information severity

#### Scenario: Degraded daemon remains visible on Devices and Modules regardless of Snapshots support
- **WHEN** `devmgrd` is unreachable or degraded while `Snapshots` is unsupported
- **THEN** `Devices` and `Modules` display the shared `devmgrd` warning banner from the daemon status source, never substituting the `Snapshots` unsupported note
