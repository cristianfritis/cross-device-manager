## REMOVED Requirements

### Requirement: Unloadable state stops the daemon
**Reason**: Replaced by bounded degraded state-store mode (recovery slice 1b) so clients can distinguish a running degraded daemon from an unreachable helper and still inspect stored snapshots while `state.json` remains untouched.
**Migration**: Startup no longer exits on an unloadable `state.json`; instead `devmgrd` enters degraded state-store mode, skips enforcement, and refuses mutations and `ListDisabledDevices` with `Io` naming the path, reason, and restart instruction.

## ADDED Requirements

### Requirement: Unloadable state enters degraded mode
At startup the daemon SHALL load `state.json` before serving requests. If the file is absent, the daemon starts normally with no recorded disables. If it cannot be read, exceeds 1 MiB, is not valid JSON, has the wrong shape, an entry that does not parse, or a `version` other than 1, the daemon SHALL log the path and the reason, leave the file byte-for-byte unchanged, create no `.bad-*` file, enter degraded state-store mode, claim `org.devmgr.Manager1`, and skip startup and hotplug enforcement. `state.json` SHALL never be quarantined.

While in degraded state-store mode:
- `StateStore` mutators SHALL refuse writes with `Io` without modifying disk or memory.
- `ApiVersion`, `SnapshotList`, and stored-vs-stored `SnapshotDiff(base, target)` (non-empty `target`) SHALL continue to succeed.
- `ListDisabledDevices` SHALL fail with `org.devmgr.Error.Io` naming the `state.json` load error and instructing the operator to repair or restore the file and restart `devmgrd`, rather than returning an empty list.
- Every mutating verb (`SetDeviceEnabled`, `LoadModule`, `UnloadModule`, `BindDriver`, `UnbindDriver`, `SnapshotCreate`, `SnapshotRestore`, `SnapshotDelete`) and live `SnapshotDiff(base, "")` SHALL fail with `org.devmgr.Error.Io` naming the same reason and restart instruction.
- For every refused verb, the degraded check SHALL run after argument and path validation (`InvalidArgs`, `NotFound`) and before criticality guards or polkit authorization, and SHALL be re-checked under the apply mutex.
- Refusal messages SHALL NOT contain any phrase the CLI classifies as "daemon unreachable", so CLI callers exit with the operation-failed code (5) rather than unreachable (4).

#### Scenario: Invalid state file starts degraded and leaves file untouched
- **WHEN** `devmgrd` starts and `state.json` contains invalid JSON or cannot be read
- **THEN** `devmgrd` stays running and owns `org.devmgr.Manager1`, logs the path and reason, leaves `state.json` byte-for-byte unchanged with no `.bad-*` sibling, and skips startup and hotplug enforcement

#### Scenario: Degraded daemon refuses ListDisabledDevices and mutations without polkit prompts
- **WHEN** `devmgrd` is in degraded state-store mode and a client calls `ListDisabledDevices`, `SetDeviceEnabled`, `LoadModule`, `UnloadModule`, `BindDriver`, `UnbindDriver`, `SnapshotCreate`, `SnapshotRestore`, `SnapshotDelete`, or `SnapshotDiff(base, "")`
- **THEN** invalid arguments still fail with `InvalidArgs` and unknown paths still fail with `NotFound`, valid calls fail with `org.devmgr.Error.Io` naming the `state.json` error and restart instruction without invoking polkit authorization, and CLI calls exit 5

#### Scenario: Degraded daemon keeps snapshot listing and stored diffs readable
- **WHEN** `devmgrd` is in degraded state-store mode and a client calls `SnapshotList` or `SnapshotDiff(base, target)` with two stored snapshot ids
- **THEN** both calls succeed and return the stored snapshot metadata and diff
