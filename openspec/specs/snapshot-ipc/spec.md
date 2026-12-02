# snapshot-ipc Specification

## Purpose

D-Bus surface for snapshots: ApiVersion 4 additive verbs on `org.devmgr.Manager1`, polkit authorization mapping, and the error taxonomy for snapshot operations.

## Requirements

### Requirement: ApiVersion 4 with additive snapshot verbs
`org.devmgr.Manager1` SHALL advertise `ApiVersion` 4. The v3 verbs remain unchanged: `SnapshotList() -> s` (JSON array of metadata: id, parent, createdAtUtc, trigger, reason, corrupt flag), `SnapshotCreate(s label) -> s` (returns id), `SnapshotRestore(s id) -> s` (returns JSON per-item outcome summary), `SnapshotDelete(s id)`. ApiVersion 4 adds one read verb: `SnapshotDiff(s baseId, s targetId) -> s` returning a JSON per-entry diff; an empty `targetId` means the current live system state. All ApiVersion 2 and 3 verbs SHALL remain unchanged — the bump is additive only. ApiVersion 4 also adds the error name `org.devmgr.Error.InvalidArgs` for malformed arguments (see daemon-hardening); pre-v4 clients that do not recognize it fall through to the existing unknown-error rule and report it as `Io`.

#### Scenario: Version negotiation
- **WHEN** a client reads `ApiVersion`
- **THEN** it receives 4 and all v2/v3 verbs still behave as before

#### Scenario: List returns chain metadata
- **WHEN** `SnapshotList` is called with snapshots present
- **THEN** the JSON includes every snapshot's id, parent, timestamp, trigger, and reason, newest first

#### Scenario: Diff against live state
- **WHEN** `SnapshotDiff(id, "")` is called
- **THEN** the returned JSON lists per-entry differences between that snapshot and the current system state

### Requirement: Polkit authorization mapping
`SnapshotCreate`, `SnapshotRestore`, and `SnapshotDelete` SHALL require a new polkit action `org.devmgr.manage-snapshots` with `auth_admin_keep`, checked via the existing raw-D-Bus `CheckAuthorization` path. `SnapshotList` and `SnapshotDiff` SHALL be callable without authorization (metadata and configuration-state reads only, no secrets). The polkit policy file SHALL ship the new action, and installation docs MUST note the policy re-install requirement when upgrading.

#### Scenario: Unauthorized restore refused
- **WHEN** a caller without polkit authorization invokes `SnapshotRestore`
- **THEN** the call fails with the existing NotAuthorized error mapping and no state changes

#### Scenario: List without auth
- **WHEN** an unprivileged caller invokes `SnapshotList` or `SnapshotDiff`
- **THEN** the result is returned without a polkit prompt

### Requirement: Error taxonomy
Snapshot verbs SHALL map failures onto the existing daemon error names: unknown id → NotFound; corrupt snapshot → Io with a message naming the quarantined file; store write failure → Io; guard-refused convergence items are NOT verb-level errors (they appear in the restore outcome summary with the verb succeeding).

A snapshot that is present but cannot be read, or exceeds the size limit, → Io with a message naming the file and the reason, the file left untouched. A restore whose `state.json` write is applied but not confirmed durable → Io after convergence finishes, with a message naming the safety snapshot. While `devmgrd` is in degraded state-store mode, `SnapshotCreate`, `SnapshotRestore`, `SnapshotDelete`, and live `SnapshotDiff(base, "")` → Io with a message naming the `state.json` load error and restart instruction, checked after argument validation and before polkit authorization. These refusals SHALL use the existing `Io` name, add no new error name or health value, and MUST NOT contain the phrases the CLI treats as "daemon unreachable", so the CLI reports them with the "operation failed" exit code (5), not "unreachable" (4).

#### Scenario: Restore of unknown id
- **WHEN** `SnapshotRestore("deadbeef")` is called and no such snapshot exists
- **THEN** the call fails with NotFound and no snapshot is taken

#### Scenario: Partial convergence still succeeds
- **WHEN** restore converges 3 entries and the guard refuses 1
- **THEN** the verb returns success with an outcome summary marking 3 applied, 1 guard-refused

#### Scenario: Restore of an unreadable snapshot
- **WHEN** `SnapshotRestore(id)` names a snapshot whose file the daemon cannot read
- **THEN** the call fails with Io naming the file and the system error, the file is not renamed, and the CLI exits 5

#### Scenario: Degraded state store refuses mutating snapshot verbs and live diff
- **WHEN** `devmgrd` is in degraded state-store mode and a client invokes `SnapshotCreate`, `SnapshotRestore`, `SnapshotDelete`, or `SnapshotDiff(id, "")`
- **THEN** the call fails with Io naming the `state.json` error and restart instruction without prompting for authorization, and the CLI exits 5; `SnapshotList` and stored-vs-stored `SnapshotDiff(idA, idB)` still succeed
