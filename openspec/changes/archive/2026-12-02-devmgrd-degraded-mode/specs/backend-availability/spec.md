## MODIFIED Requirements

### Requirement: Shared per-backend unavailability wording
When a backend (the `devmgrd` helper, the `fwupd` update provider, the `dkms` status provider, or any future source) cannot serve a view, the sentence shown to the user SHALL originate from one shared wording table in `core`, resolved as a pure function of the backend identity and an unavailability kind. The raw `core::Error::message` SHALL NOT be an input to that function, so a D-Bus name, errno value, exception name, or filesystem path cannot structurally reach a user-visible sentence. The unavailability kind SHALL be derived from `core::Error::Code`: `NotFound` → absent, `Io` → unreachable, `Permission` → not permitted, `Unsupported` → unsupported; additionally, `degraded` SHALL represent a reachable daemon whose own state store failed to load. Both frontends SHALL read the sentence through a single ViewModel accessor and SHALL NOT reword, prefix, or suffix it.

The `unsupported` kind SHALL mean that the running platform has no implementation of that backend — a fact of the build and the machine, not of the machine's configuration. Its sentence SHALL NOT invite an action, SHALL NOT name an installable package, and SHALL NOT name the platform's own mechanism, so that it stays true on any platform that later lacks the same backend.

The current shared sentences are:

| Backend | Kind | Sentence |
| --- | --- | --- |
| devmgrd | unreachable | `Device service unavailable — showing read-only system state.` |
| devmgrd | degraded | `Device service state store degraded — repair state.json and restart.` |
| fwupd | unreachable | `Firmware updates unavailable — the fwupd service is not responding.` |
| fwupd | unsupported | `Firmware updates are not available on this platform.` |
| dkms | absent | `DKMS status unavailable — DKMS is not installed on this system.` |
| dkms | unsupported | `Driver module status is not available on this platform.` |
| snapshots | unsupported | `Snapshots are not available on this platform.` |

#### Scenario: Both surfaces show the same sentence for the same backend
- **WHEN** the same backend is unavailable with the same kind and the GUI and TUI each render their degraded state
- **THEN** the text each surface displays is byte-identical and is the value returned by the shared ViewModel accessor

#### Scenario: Raw backend detail cannot reach the sentence
- **WHEN** a backend reports an error whose message contains a D-Bus name, an errno value, or a filesystem path
- **THEN** the resolved sentence is the table entry for that backend and kind, and contains none of the error message's text

#### Scenario: Unknown backend or kind still yields a sentence
- **WHEN** a backend or kind has no specific entry in the table
- **THEN** a calm generic sentence naming the backend is returned rather than an empty string, and no raw diagnostic is substituted

#### Scenario: Unsupported wording promises nothing
- **WHEN** any `unsupported` sentence in the table is rendered
- **THEN** it contains no instruction to install, start, enable, retry, or configure anything, and names no platform-specific service, package, or mechanism

#### Scenario: Absent and unsupported read differently
- **WHEN** a backend is absent on a platform that supports it and the same backend is unsupported on a platform that does not
- **THEN** the two sentences differ, and the absent sentence is the only one that refers to installation

### Requirement: Unavailability severity and escalation
A degraded backend SHALL be presented as information by default. It SHALL escalate to warning in exactly two cases: the backend is present but unreachable, degraded, or refusing (kind `unreachable`, `degraded`, or `not permitted`), or the note is explaining a verb the user attempted that the unavailability blocks. A backend that is simply absent (kind `absent`, an optional service that was never installed) SHALL remain information indefinitely. The danger role SHALL NOT be reachable for backend unavailability; danger remains reserved for an operation that ran and failed. This mirrors docs/DESIGN.md §5.5: a steady-state configuration is not an error.

A backend that is `unsupported` — the running platform has no implementation — SHALL remain information permanently and SHALL NOT escalate under any condition, including the attempted-verb case, because on such a platform no verb that depends on it is offered in the first place.

#### Scenario: Optional service absent stays calm
- **WHEN** the `dkms` provider reports absent because DKMS is not installed
- **THEN** the note renders in the information role on both surfaces, and never in warning or danger

#### Scenario: Present but unreachable or degraded warns
- **WHEN** the `devmgrd` helper is unreachable or in degraded state-store mode, or the `fwupd` service is unreachable
- **THEN** the note renders in the warning role on both surfaces, and never in danger

#### Scenario: Blocked verb escalates an otherwise calm note
- **WHEN** a user attempts a mutation that an absent backend blocks
- **THEN** the refusal is explained with the same shared sentence, raised to the warning role

#### Scenario: Danger is not reachable for unavailability
- **WHEN** any backend, any kind, and any context are mapped to a role
- **THEN** the resulting role is information or warning, never danger

#### Scenario: Unsupported never escalates
- **WHEN** a backend is unsupported on the running platform, under any view, any interaction, and any elapsed time
- **THEN** the resulting role is information, and it is never warning or danger

## ADDED Requirements

### Requirement: Daemon-answered degradation is distinct from unreachability
`ApplicationFacade` SHALL classify a failed privileged-channel read using the shared `core::isDaemonUnreachableError` predicate (shared with the CLI). A transport or activation error SHALL be recorded as `devmgrd` `unreachable`. A daemon-answered `Io` error (such as `ListDisabledDevices` failing because `state.json` could not be loaded) SHALL be recorded as `devmgrd` `degraded` with the verbatim daemon message preserved in `note.diagnostic`.

A subsequent successful `SnapshotList` SHALL clear only transport unreachability and SHALL NOT clear a recorded `degraded` state-store error, so the shared banner, diagnostic disclosure, and verb gating do not flap between device and snapshot refreshes. A subsequent successful `ListDisabledDevices` SHALL clear the degraded state.

#### Scenario: Degraded ListDisabledDevices is not reported as unreachable
- **WHEN** `devmgrd` answers `ListDisabledDevices` with an `Io` error describing an unloadable `state.json`
- **THEN** `BackendStatusVM` records `Devmgrd` with kind `Degraded` (not `Unreachable`), exposes the degraded sentence on both surfaces at warning severity, preserves the exact error text in `diagnostic`, and keeps device rows readable

#### Scenario: Successful SnapshotList does not clear degraded state or flap
- **WHEN** `refresh()` records `Devmgrd` as `Degraded` from `ListDisabledDevices` and `refreshSnapshots()` subsequently succeeds with stored snapshots
- **THEN** `SnapshotsVM` displays the returned snapshots alongside the `Degraded` banner, and the `Degraded` note remains active until `ListDisabledDevices` succeeds
