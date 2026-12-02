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

### Requirement: Restore writes state back atomically then converges hardware
`SnapshotRestore(id)` SHALL, under the apply mutex: (1) verify the snapshot's integrity; (2) atomically replace `state.json` content and devmgr-written modprobe.d files with the payload; (3) converge hardware: run an enforcement sweep so entries present in the restored state are re-applied (per-device `CriticalDeviceGuard` re-check, existing enforcement path), and for each entry present before restore but absent after, attempt to re-enable the device. Guard refusals during convergence SHALL be reported per device and MUST NOT be bypassed; restore completes with a per-item outcome summary.

If the `state.json` replacement is not written, the restore SHALL fail with the daemon's in-memory state unchanged and no hardware touched. If it is written but not confirmed durable, the restore SHALL still finish convergence (stopping would leave devices disabled with no record), log the outcome, and then fail with `Io` naming the safety snapshot and saying the restore was applied but `state.json` durability is not confirmed.

#### Scenario: Restore re-enables a device disabled after the snapshot
- **WHEN** a device was disabled after snapshot S was taken and `SnapshotRestore(S)` runs
- **THEN** the entry is removed from the store and a re-enable is attempted on the device

#### Scenario: Restore re-applies a disable removed after the snapshot
- **WHEN** a device entry present in snapshot S was re-enabled after S and `SnapshotRestore(S)` runs
- **THEN** the enforcement path re-applies the disable, subject to the criticality guard

#### Scenario: Guard refusal is reported, not bypassed
- **WHEN** convergence would disable a device that now hosts the root disk
- **THEN** that entry is marked guard-suspended, the device stays enabled, and the restore result reports the refusal

#### Scenario: State write fails during restore
- **WHEN** `SnapshotRestore(S)` runs and writing `state.json` fails before the rename
- **THEN** the verb fails with Io, `ListDisabledDevices` returns the pre-restore entries, and no device is re-enabled or disabled

### Requirement: Restore takes its own safety snapshot
Before mutating anything, restore SHALL create an `auto` snapshot of the current state (reason verb = `SnapshotRestore`), so a restore is itself undoable.

The snapshot being restored SHALL be passed as protected to that safety snapshot's creation, so pruning cannot delete it during its own restore.

#### Scenario: Undo a restore
- **WHEN** a restore turns out to be wrong
- **THEN** restoring the auto snapshot taken at restore time returns the system to its pre-restore state

#### Scenario: Restoring the oldest automatic snapshot keeps it
- **WHEN** 20 auto snapshots exist and the oldest is restored
- **THEN** the restore succeeds and the restored snapshot's file still exists afterward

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
