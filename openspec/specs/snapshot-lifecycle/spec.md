# snapshot-lifecycle Specification

## Purpose

Daemon-side snapshot lifecycle: automatic pre-mutation snapshots, consistent capture under the apply mutex, atomic restore with hardware convergence, restore undoability, documented restore limits, and delete semantics.

## Requirements

### Requirement: Automatic snapshot before every mutating verb
`RequestProcessor` SHALL create an `auto` snapshot (reason = verb + subject) before executing any mutating IPC verb (device enable/disable, module verbs, driver-override verbs, and any future mutating verb routed through it). Snapshot creation failure SHALL fail the mutating request with an `Io` error — a mutation MUST NOT proceed without its safety net. The hash-dedupe rule makes the common no-change case free.

Capturing the payload is part of snapshot creation: if the modprobe directory cannot be listed, or a `devmgr-*.conf` file cannot be read, exceeds the size limit, or has a name or content that is not valid UTF-8, the capture SHALL fail with `Io` naming the file, and the mutating verb SHALL be refused before any hardware change. An absent modprobe directory is an empty set, not a failure.

#### Scenario: Disable creates a snapshot first
- **WHEN** `SetDeviceEnabled(false)` is processed for a device
- **THEN** a snapshot whose reason records the verb and device exists before the sysfs write happens

#### Scenario: Snapshot failure blocks mutation
- **WHEN** the snapshots directory is not writable
- **THEN** the mutating verb returns an Io error and no device/module state is changed

#### Scenario: Non-UTF-8 devmgr modprobe file blocks mutation
- **WHEN** `/etc/modprobe.d/devmgr-blacklist.conf` contains a Latin-1 byte and a device disable is requested
- **THEN** the verb fails with Io naming that file and the encoding problem, no hardware is touched, and the daemon keeps running

#### Scenario: Unreadable devmgr modprobe file is never captured as empty
- **WHEN** a `devmgr-*.conf` file cannot be read by the daemon
- **THEN** snapshot creation fails with Io naming the file, and no snapshot holding empty content for it is written

### Requirement: Consistent point-in-time capture
Snapshot creation SHALL run under the daemon apply mutex so the captured payload reflects a consistent state with no concurrent mutation interleaved.

#### Scenario: Concurrent mutation serialized
- **WHEN** a snapshot creation and another mutating request race
- **THEN** the snapshot payload equals the state either fully before or fully after the other mutation, never a mix

### Requirement: Restore uses state.json as commit point and converges idempotently
`SnapshotRestore(id)` SHALL, under the apply mutex: (1) refuse while `state.json` is degraded and verify the target snapshot's integrity; (2) capture live state and write its own `auto` safety snapshot protecting `id` from pruning; (3) clean leftover regular `devmgr-*.conf.tmp` files and execute pre-commit steps — rewrite devmgr-written `modprobe.d` files and attempt to re-enable every entry present before restore but absent in the target; (4) commit `state.json` atomically via `replaceAll`; (5) converge post-commit hardware by re-applying entries present in the restored state (per-device `CriticalDeviceGuard` re-check, existing enforcement path). Guard refusals and per-item modprobe/device failures during convergence SHALL be reported per item and MUST NOT be bypassed; restore completes with a per-item outcome summary.

Placing `state.json` replacement as the commit point guarantees crash recovery without a separate journal: a crash before the commit point leaves `state.json` at the pre-restore state so the startup sweep stays aligned and rerunning `SnapshotRestore(id)` converges from any point (including a mixed set of `devmgr-*.conf` files and leftover `.tmp` files); a crash after the commit point leaves `state.json` at the target state so the startup sweep or rerunning `SnapshotRestore(id)` converges the remaining disables.

If the `state.json` replacement is not written, the restore SHALL keep the daemon's in-memory and on-disk state unchanged at the pre-restore entries, skip post-commit re-apply disables, and fail with `Io` naming the safety snapshot and explaining that pre-commit steps may have run and rerunning `SnapshotRestore` after fixing the disk error will converge. If it is written but not confirmed durable, the restore SHALL still finish post-commit convergence, log the outcome, and then fail with `Io` naming the safety snapshot and saying the restore was applied but `state.json` durability is not confirmed.

On daemon startup, leftover regular temporary files (`state.json.tmp`, `HEAD.tmp`, `*.json.tmp`, `devmgr-*.conf.tmp`) SHALL be removed on a best-effort basis without touching directories, symlinks, or non-devmgr files.

#### Scenario: Restore re-enables a device disabled after the snapshot
- **WHEN** a device was disabled after snapshot S was taken and `SnapshotRestore(S)` runs
- **THEN** the device is re-enabled before `state.json` commits, and `state.json` removes the entry

#### Scenario: Restore re-applies a disable removed after the snapshot
- **WHEN** a device entry present in snapshot S was re-enabled after S and `SnapshotRestore(S)` runs
- **THEN** `state.json` commits first and the enforcement path re-applies the disable, subject to the criticality guard

#### Scenario: Guard refusal is reported, not bypassed
- **WHEN** convergence would disable a device that now hosts the root disk
- **THEN** that entry is marked guard-suspended, the device stays enabled, and the restore result reports the refusal

#### Scenario: Interrupted restore before commit point converges on rerun
- **WHEN** `SnapshotRestore(S)` is interrupted after partial modprobe write-back or partial re-enable and before `state.json` commits
- **THEN** `state.json` still holds the pre-restore entries, the original safety snapshot remains on disk, and rerunning `SnapshotRestore(S)` removes leftover `devmgr-*.conf.tmp` files and converges modprobe, `state.json`, and hardware to S

#### Scenario: Interrupted restore after commit point converges on rerun or startup sweep
- **WHEN** `SnapshotRestore(S)` is interrupted after `state.json` commits and before all restored disables are re-applied
- **THEN** `state.json` already holds the target entries and rerunning `SnapshotRestore(S)` (or the startup enforcement sweep) disables the remaining devices

#### Scenario: State commit fails during restore
- **WHEN** `SnapshotRestore(S)` runs and writing `state.json` fails before the rename
- **THEN** the verb fails with Io naming the safety snapshot, `ListDisabledDevices` returns the pre-restore entries, post-commit disable re-apply does not run, and fixing the fault and rerunning `SnapshotRestore(S)` converges to S

### Requirement: Restore takes its own safety snapshot
Before mutating anything, restore SHALL create an `auto` snapshot of the current state (reason verb = `SnapshotRestore`), so a restore is itself undoable.

The snapshot being restored SHALL be passed as protected to that safety snapshot's creation, so pruning cannot delete it during its own restore. Automatic pruning SHALL rank auto snapshots by recency (`createdAtUtc` descending, tie-broken by HEAD-chain order) and always protect `HEAD` so a newly created off-chain `SnapshotRestore` safety snapshot is not evicted ahead of older on-chain automatic snapshots.

#### Scenario: Undo a restore
- **WHEN** a restore turns out to be wrong
- **THEN** restoring the auto snapshot taken at restore time returns the system to its pre-restore state

#### Scenario: Restoring the oldest automatic snapshot keeps it
- **WHEN** 20 auto snapshots exist and the oldest is restored
- **THEN** the restore succeeds and the restored snapshot's file still exists afterward

#### Scenario: Off-chain safety snapshot survives pruning after later verbs
- **WHEN** 19 older automatic snapshots exist, a restore creates a newer safety snapshot X, HEAD moves back to an older snapshot, and another automatic snapshot Y is created
- **THEN** pruning removes the oldest automatic snapshot while safety snapshot X remains on disk and readable

### Requirement: Documented restore limits
Restore SHALL be config-level for modules: modprobe.d content is restored, but currently-loaded modules are not force-unloaded and blacklists take effect on next boot/hotplug. Firmware SHALL never be rolled back. Both limits SHALL be stated in user-facing docs and in the restore result text where applicable.

#### Scenario: Loaded module untouched
- **WHEN** a restore removes a module blacklist entry for a module that is currently loaded
- **THEN** no module unload is attempted and the result notes config-level scope

### Requirement: Delete refuses HEAD ambiguity safely
`SnapshotDelete(id)` SHALL remove the named snapshot file. Deleting the snapshot `HEAD` names SHALL move `HEAD` to its parent. Deleting a corrupt (`.bad`) file is out of scope for the verb — quarantined files are managed manually.

#### Scenario: Delete head snapshot
- **WHEN** the newest snapshot is deleted
- **THEN** `HEAD` names its parent and a subsequent create chains from there

### Requirement: Device records and hardware stay aligned
The daemon MUST NOT leave a device disabled without a record in `state.json`, and MUST NOT report a record change as done unless it was written. Specifically:

- **Disable:** before any hardware change, the new entry SHALL be serialized; if a field is not valid UTF-8 the verb SHALL fail with `Io` naming the device (invalid bytes escaped) and touch nothing. After the hardware disable, if the record is not written, the daemon SHALL re-enable the device and fail with `Io` saying so; if the re-enable also fails, the error SHALL say the device is disabled and not recorded.
- **Enable:** the hardware enable SHALL run first, with the entry kept if it fails. If the enable succeeds and the entry's removal is not written, the device SHALL stay enabled, the entry SHALL stay in memory and on disk, and the verb SHALL fail with `Io` saying that devmgr will disable the device again on the next hotplug or restart unless the enable is retried after the disk problem is fixed. The daemon SHALL log the same text.
- **Unconfirmed writes:** a record change that is written but not confirmed durable SHALL NOT trigger a rollback, and the verb SHALL fail with `Io` saying the change was applied but its durability is not confirmed.
- **Enforcement:** before re-applying a disable on hotplug or at startup, enforcement SHALL take the apply mutex, then re-read the entry by key and stop if it no longer exists. Every enforcement write to `state.json` SHALL happen under that mutex.

#### Scenario: Disable whose record cannot be saved is rolled back
- **WHEN** the pre-verb snapshot deduplicates, a device is disabled, and writing `state.json` fails before the rename
- **THEN** the device is re-enabled, no entry exists in memory or on disk, and the verb fails with Io saying the save failed and the device was re-enabled

#### Scenario: Rollback that also fails
- **WHEN** the record cannot be saved after a disable and the re-enable fails too
- **THEN** the verb fails with Io stating both failures and that the device is disabled and not recorded

#### Scenario: Failed enable keeps the record
- **WHEN** an enable is requested for a recorded device and the hardware enable fails
- **THEN** the verb fails and the entry is still in memory and on disk

#### Scenario: Enable whose record cannot be removed
- **WHEN** the hardware enable succeeds and removing the entry from `state.json` is not written
- **THEN** the device stays enabled, the entry is kept, and the verb fails with Io saying devmgr will disable it again on the next hotplug or restart unless the enable is retried

#### Scenario: Device string that cannot be recorded
- **WHEN** a disable is requested for a device whose serial contains the byte `0xFF`
- **THEN** the verb fails with Io naming the device with that byte escaped, and the controller is never called

#### Scenario: Entry removed while enforcement waits
- **WHEN** a hotplug event arrives for a recorded device and the entry is removed before enforcement holds the apply mutex
- **THEN** enforcement does not disable the device
