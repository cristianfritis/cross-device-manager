## MODIFIED Requirements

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
