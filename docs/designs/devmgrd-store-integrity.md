# devmgrd Store Integrity (Recovery Contract, Slice 1a)

*   **Author:** cristianfritis
*   **Status:** Proposed (all sections approved by the author on 2026-12-01; reconciled with the brief)
*   **Date:** 2026-12-01
*   **Predecessor:** `concepts_brief.md` (with `goldfish_brainstorm_report.md`). Finding IDs (A–K, B1, M2, …) refer to those two files.
*   **Next step after approval:** input to `/opsx:propose` as one OpenSpec change.

--------------------------------------------------------------------------------

## Overview

`devmgrd` is the root daemon that disables devices, loads modules, and restores snapshots. It keeps two kinds of files under `/var/lib/devmgrd`: `state.json`, the list of devices the user disabled, and `snapshots/`, the undo history. Every mutating verb takes a snapshot first and refuses to act if it cannot.

This change makes the daemon tell the truth about those files. A snapshot id is returned only when the snapshot can be restored. A file that cannot be read is reported as unreadable, not as corrupt or empty. Memory changes only after the disk does. A device is never left disabled without a record.

This is slice 1a of three. It changes no file format, adds no file, adds no daemon mode, and changes no D-Bus signature. Slice 1b (degraded mode and its client change) and slice 2 (crash-safe restore order) are separate changes.

## The Problem

The daemon's safety rule is that no change happens without a way back. Probes run on 2026-12-01 against the current sources show the rule breaking in ordinary conditions, with no attacker and no hardware fault:

*   **The safety net can be missing while the daemon says it exists.** If the file `HEAD` points to is missing or corrupt, `put()` still returns its id, and the mutation goes ahead (A). A snapshot over 1 MiB is written, then rejected as corrupt on first read (C). Restoring the oldest of 20 automatic snapshots deletes the snapshot being restored (J). A manual snapshot can become an automatic one and later be pruned (M2).
*   **Read errors destroy data.** A valid snapshot that cannot be opened (for example, wrong owner) is moved to quarantine as corrupt (F). An unreadable `devmgr-*.conf` file is captured as empty, and restoring that snapshot empties the real file (I); an unreadable directory makes a restore delete every such file (M3). The shipped systemd unit drops `CAP_DAC_OVERRIDE`, so a wrong owner or mode is enough to trigger this (M17).
*   **Memory, disk, and hardware drift apart.** If saving `state.json` fails, memory already holds the change (D, K). A disable changes hardware before the record is saved, so a failed save leaves no record on disk (B1). An enable deletes the record before touching hardware, so a failed enable leaves the device disabled with no record (B11). Hotplug enforcement can disable a device whose record was removed a moment earlier (B10).
*   **Unexpected bytes escape as exceptions.** A non-UTF-8 byte in a `devmgr-*.conf` file makes snapshot creation throw (H). On the D-Bus thread this becomes a generic error. On the hotplug thread, the same kind of throw would terminate the daemon (M4).
*   **Version and identity checks are loose.** `formatVersion` 4294967297 is accepted as version 1 (B). Repairing a snapshot can create two list rows with one id (B14), or a snapshot that is its own parent (B15).

Users are unaffected until one of these conditions occurs. When one does, the user either loses their undo without being told, or loses device or module configuration. This is prevention before a stable release; no incident is known.

**Proposed solution in one line:** classify every read and write result precisely, make snapshot creation verify what it returns, apply each state change to disk before memory and hardware, and roll back hardware when the record cannot be saved.

## Goals

Each goal is a rule the daemon must follow after this change. Each one has at least one deterministic test that fails on today's code.

1.  **A returned snapshot id is restorable.** Snapshot creation returns an id only if that id's file exists, parses, matches its hash, and has been flushed to disk. This holds for every path, including deduplication against `HEAD` and reuse of an existing file (A, M20).
2.  **Repair keeps one history.** If the file for an id is missing, it is written again. If it is corrupt, it is quarantined first, and quarantine must succeed (M6). The repaired snapshot never names itself as parent (B15). Listing shows one row per id, and a healthy file wins over a quarantined one (B14).
3.  **Only content can be called corrupt.** Absent means "no such file" and nothing else. Any other read error is reported as an error and leaves the file untouched. Only bytes that were read in full and failed validation are quarantined. This applies to snapshots, `HEAD`, the snapshot directory, and captured `devmgr-*.conf` files and their directory (F, I, M3, M5). `HEAD` is never quarantined (M19).
4.  **The same size limit applies to writing and reading.** A snapshot over the limit is refused before it is written (C). An existing snapshot over the limit, or one that cannot be read, is listed with the existing `unsupported` health value. The reason appears in the read error, and the file is left in place (B17).
5.  **Version numbers are compared without narrowing.** A version above the known one is `unsupported` and untouched; a version below 1, or not an integer, is corrupt (B, N1).
6.  **No exception crosses a store or thread boundary.** Non-UTF-8 content in a `devmgr-*.conf` file is refused with an error that names the file (H). Device strings that cannot be stored are refused before any hardware change. The hotplug callback and the startup sweep catch and log instead of terminating (M4).
7.  **Memory follows disk.** A state change is saved first and applied to memory after. A write reports one of three results: not written, written, or written but not confirmed durable. Memory follows the disk in the last two (D, K, B16).
8.  **A device is never left disabled without a record.** If the record cannot be saved after a disable, the device is re-enabled and the error names both results (B1). An enable removes the record only after the hardware change succeeds (B11). Enforcement re-reads the record under the apply lock before acting (B10).
9.  **The snapshot being restored survives the restore.** Pruning accepts a set of protected ids, and the restore passes its source (J).
10. **A manual snapshot stays manual.** Creating a manual snapshot when the state matches an existing automatic snapshot marks that snapshot manual, with the user's label, so pruning skips it (M2).
11. **Every new refusal says what failed.** The error names the operation, the file, and the system error.

## Non-Goals

*   **Degraded mode for `state.json` and the client change (B13).** These are slice 1b. Slice 1a closes G's data loss by failing the start instead (Q1).
*   **Crash-safe restore order (B20), rerunning `SnapshotRestore` after a crash, cleanup of `.tmp` files, and keeping the newest safety snapshot (M1).** These are slice 2.
*   **Any journal or new state file.** Rejected during brainstorming.
*   **D-Bus changes.** No new verb, property, error name, or health value; ApiVersion stays 4.
*   **Snapshot format changes.** Format v1 and its hashes stay readable by 0.6.
*   **Fuzzing.** No libFuzzer, no long-running or D-Bus fuzzing.
*   **Defense against a malicious root user.**
*   **Undoing module load/unload or manual driver bind/unbind.** These write no state entry today.
*   **Automatic rollback or boot-time recovery.**

## Open Questions

None. Q1–Q5 were decided by the author on 2026-12-01; each decision is recorded in the Technical Plan section it affects.

## Critical User Journeys (CUJs)

### CUJ 1: A snapshot file has the wrong owner

*   **Given**: A snapshot file is readable by its owner only, and the owner is not root, after a manual copy.
*   **When**: The user opens the Snapshots tab, or runs `devmgr snapshot list`.
*   **Then**: The snapshot is listed as `unsupported`. Restoring it fails with an error naming the file and "permission denied". The file is not renamed. After the owner is fixed, it lists as healthy.

### CUJ 2: Disable when the state file cannot be saved

*   **Given**: The disk holding `/var/lib/devmgrd` is full, and the latest snapshot already matches the current state.
*   **When**: The user disables a USB device.
*   **Then**: The verb fails. The device ends enabled, and memory and disk show no record for it. The error says the save failed and the device was re-enabled. If the re-enable also failed, the error says that too.

### CUJ 3: Restore the oldest automatic snapshot

*   **Given**: 20 automatic snapshots exist.
*   **When**: The user restores the oldest one.
*   **Then**: The restore succeeds and the snapshot file is still in the store afterward.

### CUJ 4: A hand-edited `devmgr-*.conf` file with a Latin-1 byte

*   **Given**: An administrator saved `/etc/modprobe.d/devmgr-blacklist.conf` in Latin-1.
*   **When**: The user disables a device or creates a snapshot.
*   **Then**: The verb fails with an error naming that file and the encoding problem. The daemon keeps running. After the file is saved as UTF-8, the verb works.

### CUJ 5: A manual snapshot of unchanged state

*   **Given**: The latest automatic snapshot matches the current state.
*   **When**: The user creates a manual snapshot labelled "before kernel upgrade".
*   **Then**: The returned snapshot is listed as manual with that label, and it survives any number of later automatic snapshots.

### CUJ 6: The file `HEAD` names was deleted

*   **Given**: Someone deleted the snapshot file that `HEAD` names.
*   **When**: The user disables a device and the state matches that snapshot.
*   **Then**: The snapshot file is written again before the hardware changes. The snapshot list shows it once, and its parent is not itself.

## Technical Plan (Architecture)

The change stays inside `devmgrd`: `daemon/` plus one shared constant. Clients, the D-Bus adaptor, `platform/linux/`, and the on-disk format are unchanged. The five design decisions (Q1–Q5) were made by the author on 2026-12-01 and are recorded where they apply: Q1 and Q4 in section 3, Q3 in section 4, Q2 and Q5 in section 5.

### 1. One file-access layer with explicit results

`daemon/src/atomic_file.cpp` already holds the store's shared file rules. This change gives it three primitives. Every store and the snapshot service call these instead of `ifstream`, `fs::exists`, or `directory_iterator`.

| Primitive | Result | Replaces |
|---|---|---|
| `readFileBounded(path, maxBytes)` | `Absent` (ENOENT only), `Bytes`, `TooLarge`, or `Failed(errno, text)` | `ifstream` + `json::parse(stream)`, `fs::exists(…, ec)`, `fs::file_size` |
| `listDirectory(dir)` | `Absent`, `Names`, or `Failed` | `directory_iterator` with a swallowed `error_code` |
| `atomicWriteFile(dir, name, bytes)` | `NotWritten(error)`, `Durable`, or `WrittenNotDurable(error)` | today's `Result<void>` |
| `quarantineFile(dir, name)` | `Result<string>`: the new name, or an error if the rename failed | today's string, which reports success even on failure |

*   `readFileBounded` uses `open`, `fstat`, and `read`, so a mid-read I/O error is a `Failed`, not a C++ stream exception (M5). It rejects anything that is not a regular file and opens with `O_NONBLOCK`, so a FIFO cannot block the daemon.
*   `atomicWriteFile` opens the directory before the rename. Only a failure of the final directory `fsync` produces `WrittenNotDurable`, and that result means the new content is on disk.
*   Parsing always happens on bytes that were read in full. `json::parse(bytes, nullptr, false)` cannot throw, so a parse failure is always a content failure.

### 2. Snapshot store (`JsonSnapshotStore`)

**Reading a snapshot** classifies each file into exactly one outcome:

```text
readFileBounded(<id>.json, kJsonMaxBytes)
  Absent    -> NotFound (or "corrupt, quarantined as X" if a .bad sibling exists)
  Failed    -> Io error, file untouched            -> list health: unsupported
  TooLarge  -> Io error, file untouched            -> list health: unsupported
  Bytes     -> parse + shape + version + hash
               not JSON / wrong shape / hash mismatch / version < 1  -> quarantine -> corrupt
               version > known (any integer width)                    -> untouched -> unsupported
               ok                                                     -> healthy
```

`unsupported` keeps its existing wire string. Its meaning grows from "newer format" to "present but cannot be used, file untouched". The reason travels in the `read()` and restore error text (B17). Version checks read the JSON number without narrowing: an unsigned value above `INT64_MAX` counts as "newer", not "negative" (B, N1).

**Writing a snapshot (`put`)** verifies before it reports an id:

```text
id = sha256(canonical payload)            (unchanged: format v1)
doc = serialize; catch encoding error -> error naming the offending field   (H)
if size(doc) > kJsonMaxBytes -> error, nothing written                      (C)
existing = read(id) as above
  healthy     -> fsync file + dir (M20); M2 promotion if needed; HEAD := id
  Absent      -> write doc; HEAD := id
  corrupt     -> quarantine (must succeed, M6) -> write doc; HEAD := id
  unsupported -> error, nothing written (never overwrite an unusable-but-present file)
prune(protected ids)
return id
```

*   **Parent rule (B15).** A new document's parent is `HEAD`, unless `HEAD` equals the id being written. In that case the parent is the one recorded in the old or quarantined document when it is a valid id other than this one, and null otherwise. A snapshot never names itself.
*   **Manual promotion (M2).** If the caller asks for a manual snapshot and the existing file is automatic, the store rewrites that file with `trigger = manual` and the user's label. The id does not change, because it hashes only the payload. An existing manual snapshot keeps its first label.
*   **Protected ids (J, B3).** `ISnapshotStore::put` gains a parameter: the set of ids pruning must keep. `SnapshotService::restore` passes `{source id}`. Pruning also never deletes the id it is returning.
*   **`HEAD`.** Absent or empty means no history. Text that is not a 64-character lowercase hex id is treated as no history and logged; it is never quarantined (M19). A `Failed` read is an error, so `put` refuses, and with it every mutation.
*   **Listing (B14).** One row per id. A healthy `<id>.json` hides `.bad-*` files of the same id, and several `.bad-*` files of one id produce one corrupt row. A `Failed` directory listing is an error, not an empty list.

### 3. State store (`StateStore`)

Every mutator follows the same steps: copy the entries, apply the change to the copy, serialize, write, then adopt the copy in memory.

| Write result | Memory | Method returns |
|---|---|---|
| `NotWritten` | unchanged | error |
| `WrittenNotDurable` | adopts the copy (disk already has it) | `WrittenNotDurable`; the verb returns `Io` |
| `Durable` | adopts the copy | success |

Mutators return the three-valued `WriteOutcome` from §1, not `Result<void>`, because callers must tell "not written" from "written but not confirmed durable": only the first may trigger the B1 rollback. **Rule (decided by author, matching the brief's Analysis item 3): an unconfirmed write is never reported as success.** The memory adopts what the disk holds, no rollback runs, and the verb returns `Io` saying the change was applied but its durability is not confirmed. The same rule applies to the snapshot store. Serialization exceptions are caught and reported as `NotWritten` (M4).

**Loading (Q1, decided by author: fail the start).** `load()` reads `state.json` through `readFileBounded`. Absent means a first run with no entries. Any other outcome leaves the file untouched and makes `devmgrd` exit with an error naming the path and the reason. This covers a read failure, an oversized file, invalid JSON, a wrong shape, and an unknown `version`. `state.json` is never quarantined again (G). Slice 1b keeps exactly this error from `load()` and changes only what `main.cpp` does with it: enter degraded mode instead of exiting.

*   `main.cpp` loads the state **before** requesting the bus name. Today it requests the name first (`main.cpp:97-106`). A daemon that exits must not briefly own `org.devmgr.Manager1`.
*   Consequence the author accepted: under systemd, `Restart=on-failure` retries until the start limit is reached, and D-Bus activation then fails. Clients see "daemon unreachable" and the CLI exits 4. The reason is only in the journal (`journalctl -u devmgrd`) until slice 1b.
*   The four tests in `tests/unit/test_state_store.cpp` (lines 80-129) that expect move-aside-and-start-empty are inverted on purpose (B18).

**Size limit (Q4, decided by author: same limit both ways).** `state.json` uses the snapshot constant `kJsonMaxBytes` (1 MiB) on read and on write. A read over the limit is `TooLarge`, so the daemon does not start (Q1). A write over the limit is `NotWritten`, so a disable is rolled back (goal 8). In practice neither check fires: every snapshot contains all entries with deeper indentation, so `state.json` is always smaller than the pre-verb snapshot that already passed the same limit. The check stays so that a future write path without a snapshot cannot recreate C. Both stores use the existing `validation::kJsonMaxBytes` from `request_validation.hpp`, which `snapshot_store.cpp` already includes; nothing moves.

### 4. Snapshot service (`SnapshotService`)

*   `capturePayload()` returns `Result<SnapshotPayload>`. An absent modprobe directory is still an empty set: the existing test `MissingModprobeDirIsTolerated` keeps passing. A failed directory listing, a failed or oversized read of a `devmgr-*.conf` file, or a file name or content that is not valid UTF-8 is an error naming the file (H, I, M3). `create`, `diff`, and `restore` propagate it, so `snapshotBefore` refuses before any hardware changes.
*   `restore()` passes `{id}` as protected to its safety `put()` (J). It keeps today's step order, since the order change is slice 2. A `replaceAll` that is `NotWritten` aborts with memory unchanged (K). A `replaceAll` that is `WrittenNotDurable` does **not** abort: the new state is on disk, so stopping would leave devices disabled with no record. Convergence runs to the end, the outcome is logged, and the verb returns `Io` naming the safety snapshot and saying the restore was applied but `state.json` durability is not confirmed.
*   **Snapshots damaged before this change (Q3, decided by author: document only).** A snapshot captured by an older daemon may hold empty content for a `devmgr-*.conf` file that was unreadable (I), or no files if the directory was unreadable (M3). Its hash is valid and format v1 has no marker, so it cannot be told apart from a legitimate snapshot. `writeBackModprobe` keeps its current behavior: no heuristic guard. Restoring such a snapshot can empty or delete real files. The damage is reversible: after this change, the restore's safety snapshot is a correct capture taken before anything is touched, and restoring that `safety_id` brings the files back. A guard against empty-over-non-empty writes was rejected because it does not cover M3 and would block restores to an intentionally emptied file. A broader guard was rejected because it would block the normal rollback to a state with no `devmgr-*.conf` files.

### 5. Request processor and enforcement: disk before memory, records before silence

```text
Disable (B1)                                Enable (B11)
------------                                ------------
snapshotBefore            (refuse on error) snapshotBefore            (refuse on error)
build entry, serialize it (Q5)            find entry (hint = lastDriver)
controller.setEnabled(false)                controller.setEnabled(true, hint)
store.upsert(entry)                           failed -> return error; entry kept
  NotWritten -> controller.setEnabled(true)  store.remove(key)
                return "save failed; device    NotWritten -> keep device enabled;
                re-enabled" (or both errors)                 return error (Q2, below)
```

*   **Device strings that cannot be stored (Q5, decided by author: refuse before hardware).** `applyDisable` builds the entry and serializes it before calling the controller. If any field is not valid UTF-8, the verb returns `Io` naming the device, with the bad bytes escaped, and nothing is touched. Replacing bytes at serialization was rejected because memory would differ from disk (goal 7) and the reloaded key would stop matching the live device (M18). Normalizing in `makeDeviceKey` was rejected for this slice because it changes `core` and a lossy replacement can make two devices share one key.
*   **Enable whose record cannot be removed (Q2, decided by author: leave enabled, report).** The device stays enabled, and memory and disk keep the entry, so memory still equals disk (goal 7). The verb returns `Io`, and the daemon logs the same text. The text says the hardware was enabled, `state.json` could not be updated, and enforcement will disable the device again on the next hotplug or restart unless the enable is retried after the disk problem is fixed. Re-disabling at once was rejected: on a full or read-only `/var` it would keep the user from re-enabling a device they may need to repair the system. In practice this path is narrow: on a full or read-only disk `snapshotBefore` usually fails first and refuses the whole verb (`request_processor.cpp:141`). It is reached when the pre-verb snapshot deduplicates.
*   **Enforcement (B10).** `maybeReapply` takes the apply mutex first, runs the criticality probe, then re-reads the entry by key. If the entry is gone, it stops. The guard check, the hardware call, and every store write (including `setGuardSuspended`, today outside the lock at `enforcement_service.cpp:78`) run under the lock. Probing before the re-read lets a test remove the entry from inside a fake probe and prove the re-read happens. `sweep()` and `onHotplug()` catch every exception and log it, keeping the class's documented "never throws" promise and covering the hotplug thread (M4).
*   **Bytes in error text (M4).** Every error that names a file or device string escapes bytes that are not valid UTF-8 (as `\xNN`). D-Bus strings must be valid UTF-8, so an unescaped name would break the error reply itself.
*   **Error text (goal 11).** New refusals use the existing `Io` code. The text names the operation, the file, and the `strerror` text. It must not contain the strings the CLI treats as "daemon unreachable" (`cli/src/cli.cpp:34-60`), so the CLI still exits 5, not 4 (M13).

### 6. Specs and documents

*   `openspec/specs/snapshot-store/spec.md`: deduplication only against a verified file; manual promotion; protected ids in pruning; one row per id; only fully read bytes may be quarantined; equal size limit on write and read; `unsupported` for unusable-but-present files; the parent rule.
*   `openspec/specs/snapshot-lifecycle/spec.md`: the source snapshot survives its restore; capture failure refuses the mutating verb; the disable rollback and enable ordering.
*   `openspec/specs/daemon-hardening/spec.md`: new requirement that store I/O results are classified and that no exception crosses a store or thread boundary.
*   `docs/COMPATIBILITY-POLICY.md` §2: strict version comparison; the wider meaning of `unsupported`.
*   User-facing restore limits (Q3): `README.md` "Restore limits", `BETA-TESTING.md` "Before you start", and `docs/RELEASE-NOTES-TEMPLATE.md` "Known limitations" each gain one entry. Restoring a snapshot taken by an earlier version can empty or delete a `devmgr-*.conf` file that was unreadable when that snapshot was taken; check the restore result and undo with the safety snapshot it names.

### Data flow after the change (disable)

```text
D-Bus SetDeviceEnabled(path, false)
  -> validate -> guard -> polkit -> lock applyMutex
  -> SnapshotService::create
       capturePayload: StateStore entries + devmgr-*.conf  -- any Failed/encoding -> Io, stop
       JsonSnapshotStore::put: verify-or-write, HEAD, prune(protected) -- not verified -> Io, stop
  -> controller.setEnabled(false)                          -- fails -> Io, nothing recorded
  -> StateStore::upsert: copy -> write -> adopt
       NotWritten -> controller.setEnabled(true) -> Io "save failed; device re-enabled"
  -> reply
```

## Alternatives Considered

Alternatives come from `concepts_brief.md` ("Alternatives Weighed") and from decisions Q1–Q5. One was rejected while drafting and has not been confirmed by the author; it is marked.

### Alternative A: Fuzz the validators and `snapshot_json` with libFuzzer

*   **Pros**: Finds crashes in parsers with little test-writing effort; was the original stretch task 7.1 of beta-06.
*   **Cons**: The daemon accepts no JSON over D-Bus, and the adaptor only *serializes* with `snapshot_json`. The JSON the daemon parses comes from its own files. A crash-only fuzzer would not detect A, C, D, F, G, I, J, or K, which are wrong results, not crashes.
*   **Reason for Rejection**: Rejected by author: it targets code that does not handle untrusted input in the daemon, and it misses the defects that matter. Continuous fuzzing and fuzzing over D-Bus were rejected by author as out of scope.

### Alternative B: Add tests for today's behavior without a written contract

*   **Pros**: Smallest change; no spec edits.
*   **Cons**: For the failure cases, the specs do not say what correct behavior is, so the tests would freeze the current behavior, including the defects.
*   **Reason for Rejection**: Rejected by author: the contract must exist before the tests.

### Alternative C: Replace the JSON stores with SQLite or another database

*   **Pros**: Transactions would make memory/disk consistency and crash safety a library concern.
*   **Cons**: New dependency in a privileged daemon, a data migration, a new on-disk format that 0.6 cannot read, and a larger privilege-audit surface.
*   **Reason for Rejection**: Rejected by author: keep the JSON stores and avoid heavy dependencies.

### Alternative D: Keep quarantining on any read failure (current behavior)

*   **Pros**: No change; a bad file never blocks the daemon.
*   **Cons**: A permission or I/O error says nothing about the content. Valid snapshots are moved away (F), and valid `state.json` files are replaced by an empty state (G).
*   **Reason for Rejection**: Rejected by author: only bytes read in full and failed validation may be called corrupt.

### Alternative E: Encode invalid bytes in the snapshot format (format v2 or an optional field)

*   **Pros**: Would let the daemon capture any `devmgr-*.conf` file, whatever its encoding.
*   **Cons**: A 0.6 daemon drops an unknown field, computes a different hash, and quarantines the snapshot. Encoding the bytes inside the existing string field is worse: an older daemon would write the encoded text into `/etc/modprobe.d`. A format bump needs a migrator and downgrade checks (`docs/COMPATIBILITY-POLICY.md` §2).
*   **Reason for Rejection**: Rejected by author: format v1 and its hashes stay readable by 0.6; non-UTF-8 content is refused with an error naming the file.

### Alternative F: `state.json` handling before slice 1b (Q1)

*   **Leave `load()` unchanged until 1b.** Pros: no startup change. Cons: the silent loss of every recorded disable (G) stays reachable on shipped systems (M17).
*   **Minimal degraded mode now (no mode flag; mutators return the load error).** Pros: reads keep working. Cons: `SnapshotDelete` bypasses it, `ListDisabledDevices` returns an empty list as if nothing were disabled, enforcement goes silent, and the GUI shows "unreachable" (B13). It is slice 1b without its verb table.
*   **Quarantine an invalid `state.json` and start empty.** Cons: on the next start the file is absent, which looks like a first run.
*   **Reason for Rejection**: Rejected by author: fail the start with the file untouched until slice 1b replaces the exit with degraded mode. The brief had listed "refuse to start" as not proposed, because clients would only see an unavailable daemon; the author accepted that cost for slice 1a to close the data-loss path now. Confirmed again during reconciliation with the brief: the draft supersedes the brief on this point.

### Alternative G: Enable whose record cannot be removed (Q2)

*   **Re-disable the device at once.** Pros: hardware matches the record immediately. Cons: a second hardware change, and on a full or read-only `/var` the user cannot re-enable a device they may need to repair the system.
*   **Remove the entry from memory only.** Cons: memory differs from disk (goal 7); after a restart the entry returns and the device is disabled without warning.
*   **Reason for Rejection**: Rejected by author: keep the device enabled and the record unchanged, and return an error saying enforcement will disable it again unless the enable is retried after the disk is fixed.

### Alternative H: Guard against snapshots damaged before this change (Q3)

*   **Refuse to write empty content over a non-empty file.** Cons: does not cover snapshots missing whole files (M3), and blocks restoring a file the user emptied on purpose.
*   **Also refuse to remove files when the target snapshot has none.** Cons: blocks the normal rollback to a state with no `devmgr-*.conf` files.
*   **Reason for Rejection**: Rejected by author: document the risk and the undo through the safety snapshot; keep `writeBackModprobe` free of heuristics.

### Alternative I: Size limit for `state.json` (Q4)

*   **A higher limit on read only.** Cons: a future write path without a snapshot could write a file the next load rejects, which recreates C.
*   **No limit.** Cons: a damaged, very large file causes an unbounded allocation at startup.
*   **Reason for Rejection**: Rejected by author: the snapshot limit applies to `state.json` on read and on write.

### Alternative J: Device strings that are not valid UTF-8 (Q5)

*   **Replace invalid bytes when serializing.** Cons: memory differs from disk (goal 7), and after a restart the stored key no longer matches the live device (M18).
*   **Normalize in `makeDeviceKey` (`core`).** Pros: memory, disk, and matching agree. Cons: changes shared `core` code, and a lossy replacement lets two devices share one key.
*   **Reason for Rejection**: Rejected by author for this slice: refuse before any hardware change. An injective escape in `makeDeviceKey` is the path if such devices must be supported (Future Improvements).

### Alternative K: Protect the restore source with a separate prune call

*   **Mechanism**: `put()` stops pruning; callers call `prune(protectedIds)` after their operation.
*   **Pros**: `put()` gets simpler and the interface does not grow a parameter.
*   **Cons**: Every caller must remember to prune, and to prune after the operation. A forgotten call lets automatic snapshots grow without limit, and a call made too early recreates J.
*   **Reason for Rejection**: Rejected while drafting, **not yet confirmed by the author**: passing the protected ids to `put()` keeps pruning in one place.

### Alternative M: Report an unconfirmed write as success with a warning

*   **Mechanism**: When only the final directory `fsync` fails, the store returns success with a "not durable" flag; the verb succeeds and logs a warning.
*   **Pros**: The user does not see an error for a change that is on disk and will usually survive.
*   **Cons**: Promises persistence nobody confirmed; a power cut right after can revert a change the verb reported as done. It also needs a second rule, because the snapshot store must refuse in that case to stay fail-closed.
*   **Reason for Rejection**: Rejected by author during reconciliation with the brief: one fail-closed rule; an unconfirmed write is reported as `Io` with the applied change named.

### Alternative L: Recovery journals (program level, affects slices 2 and later)

*   **Restore journal `{source_id, safety_id}`.** Cons found in Goldfish review: no exit while pending except success (B2), stale journals replaying old state after a downgrade or power loss (B4), undefined completion (B6), and a second state machine in a privileged daemon.
*   **Disable-intent journal, or intent stored as a `state.json` entry.** Cons: after an unbind, "no driver" is ambiguous, so the record cannot be completed from hardware; an entry written first would be applied by the startup sweep after a crash.
*   **Additive D-Bus property for pending recovery (ApiVersion 5).** Deferred by author.
*   **Reason for Rejection**: Rejected by author: slice 2 makes the `state.json` write the commit point of a restore (B20); a failed disable save is rolled back at once (goal 8).

## Non-Functional Requirements

*   **Security & Privacy**: No new privilege, path, capability, or IPC surface; `docs/PRIVILEGE-AUDIT.md` and `devmgrd.service` are unchanged. The new `readFileBounded` refuses non-regular files and opens with `O_NONBLOCK`, so a FIFO or device node planted in a store directory cannot block the root daemon. Error text escapes invalid bytes, so a crafted file name cannot break a D-Bus reply.
*   **Performance & Latency**: Each mutating verb gains at most one extra read of the snapshot it deduplicates against (≤ 1 MiB, normally a few KiB), plus two `fsync` calls when an existing file is reused (M20): about nine `fsync` calls per verb instead of six. Mutating verbs are user-driven and rare. Listing cost is unchanged: one read and hash per snapshot file, as today.
*   **Rollout & Rollback**:
    *   *Upgrade from 0.6:* format v1, `state.json` v1, and ApiVersion 4 are unchanged, so existing data loads with no migration. Two behaviors are new for existing installs: a `state.json` that 0.6 would have quarantined now stops the daemon (Q1), and a snapshot over 1 MiB, or one the daemon cannot read, now lists as `unsupported` instead of being quarantined.
    *   *Downgrade to 0.6:* every file this version writes is one 0.6 already reads. A 0.6 daemon will again quarantine an invalid `state.json` and unreadable snapshots, which is its existing behavior.
    *   *Rollback of this change:* revert the commits; no data conversion is involved.
    *   *Client compatibility:* no new health string, error name, or verb. Refusals use the existing `Io` code with text the CLI maps to exit 5.

--------------------------------------------------------------------------------

### Future Improvements

*   **Persistent display of partial-success errors (B19).** The Q2 error ("hardware enabled, record not updated") must stay visible in the GUI and TUI instead of a 4-second status message. This is a client change for slice 1b.
*   **Devices whose `serial` is not valid UTF-8 (Q5).** The author reports that some USB HID dongles and disks expose such serials on Linux; this was not verified in this design. Slice 1a refuses to disable them. Supporting them means normalizing in `makeDeviceKey` with an injective escape (for example `\xNN` for every invalid byte and for the backslash itself), so no two devices can share a key. A lossy replacement such as U+FFFD must not be used.
*   **Enabling while the state disk is full or read-only (M8).** Every mutating verb, including Enable, takes a snapshot first, so a full or read-only `/var/lib/devmgrd` blocks re-enabling a device through devmgr. Whether Enable may proceed without a new snapshot when the pre-verb state is already saved is a separate decision.

--------------------------------------------------------------------------------

## Detailed Implementation Plan

Everything below is slice 1a, delivered as one OpenSpec change. Order matters only where stated: section A first (every other part calls it), then B–D in any order, then E. Each finding ID names the test that proves it.

### Target Files to Create/Modify

#### A. File-access layer

##### 1. `daemon/include/devmgr/daemon/atomic_file.hpp` (Modify)

*   **Type / Scope**: Daemon library header.
*   **Proposed Changes**:
    *   `struct ReadOutcome { enum class Kind { Absent, Bytes, TooLarge, Failed } kind; std::string bytes; int err; std::string detail; }`.
    *   `ReadOutcome readFileBounded(const std::filesystem::path& path, std::size_t maxBytes)`.
    *   `struct DirListing { enum class Kind { Absent, Names, Failed } kind; std::vector<std::string> names; int err; std::string detail; }` and `DirListing listDirectory(const std::filesystem::path& dir)`.
    *   `struct [[nodiscard]] WriteOutcome { enum class Kind { NotWritten, Durable, WrittenNotDurable } kind; core::Error error; core::Result<void> toResult() const; }`. `error` is empty for `Durable`. `toResult()` maps both other kinds to `tl::unexpected(error)` for callers that do not need the distinction. `atomicWriteFile` returns it instead of `Result<void>`.
    *   `core::Result<std::string> quarantineFile(dir, fileName)`: an error when the rename fails.
    *   `bool isValidUtf8(std::string_view)`, `std::string escapeForMessage(std::string_view)` (each invalid byte and each backslash becomes `\xNN`), and `std::string ioFailureText(std::string_view operation, const std::filesystem::path& path, int err)` returning `"<operation> <escaped path>: <strerror>"`.
    *   Header comments updated: quarantine is no longer best-effort.
*   **Why**: Goals 3, 6, 7, 11 (F, I, M3, M5, M6, B16, M4).

##### 2. `daemon/src/atomic_file.cpp` (Modify)

*   **Type / Scope**: Daemon library.
*   **Proposed Changes**:
    *   `readFileBounded`: `open(O_RDONLY | O_CLOEXEC | O_NONBLOCK)`. `ENOENT` → `Absent`; any other error → `Failed`. `fstat`; not `S_ISREG` → `Failed` ("not a regular file"); `st_size > maxBytes` → `TooLarge`. Read in a loop until EOF, retrying `EINTR`; a `read` error → `Failed`; more than `maxBytes` read (the file grew) → `TooLarge`. Always `close`.
    *   `listDirectory`: `opendir`/`readdir`; `ENOENT` on open → `Absent`; other open errors and `readdir` errors → `Failed`. Skips `.` and `..`. Names are returned unsorted, as today.
    *   `atomicWriteFile`: create the directory (an error → `NotWritten`); open the directory (`O_RDONLY | O_DIRECTORY`) **before** writing; write `<name>.tmp` with `open(O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)` and a full `write` loop (short writes and `EINTR` handled); `fsync`; `close`; `rename`. Any failure up to and including the rename removes the tmp file and returns `NotWritten`. After the rename, a failed `fsync` of the held directory descriptor returns `WrittenNotDurable`.
    *   `quarantineFile`: same naming scheme; returns the error from `rename`.
*   **Why**: The C++ stream path turns a mid-read `EIO` into an exception or a silent short read (M5); the error code from `fs::exists` is discarded today (M3).

#### B. Snapshot store

##### 3. `daemon/include/devmgr/daemon/snapshot_store.hpp` (Modify)

*   **Type / Scope**: Storage seam.
*   **Proposed Changes**:
    *   `ISnapshotStore::put(payload, trigger, reason, createdAtUtc, const std::set<std::string>& protectedIds)`. `JsonSnapshotStore` is the only implementation, and `SnapshotService` the only caller.
    *   Interface comments rewritten: `read()` returns `NotFound` for absent, `Io` for corrupt (quarantined) **and** for unreadable or oversized (untouched), and `Unsupported` for a newer format. `list()` reports unusable-but-present files as `unsupported`.
    *   Private: `readLocked` returns an internal `struct ReadResult { core::Result<core::Snapshot> snap; enum class Disposition { Healthy, Absent, Quarantined, Untouched } disposition; std::optional<std::string> recoveredParent; }` so `scanOneLocked` and `put` can tell "quarantined" from "left untouched" without parsing error text. `pruneLocked(const std::set<std::string>& keep)`.
*   **Why**: Goals 1, 2, 4, 9 (A, B14, B17, J).

##### 4. `daemon/src/snapshot_store.cpp` (Modify)

*   **Type / Scope**: Daemon library.
*   **Proposed Changes**:
    *   `parseFile(path)` → `readFileBounded(path, validation::kJsonMaxBytes)`, then `json::parse(bytes, nullptr, false)` only for `Bytes`.
    *   `readLocked(id)` classification, as in Technical Plan §2. Version rule: `formatVersion` must be `is_number_integer()`. An unsigned value above `INT64_MAX`, or any value above `kSnapshotFormatVersion`, is `Unsupported`; a value below 1 is corrupt. `recoveredParent` comes from `bestEffortMeta` of the bytes when they parse, keeping it only if it is a valid id other than `id`.
    *   `headLocked()`: `readFileBounded(dir/"HEAD", 128)`. `Absent` or empty → no HEAD. Not exactly 64 lowercase hex characters → no HEAD, plus one `spdlog::warn` naming the content length. `Failed`/`TooLarge` → `Io` error. Never quarantines.
    *   `put(...)`:
        1. Serialize inside `try`. A `json::type_error` becomes `Io`: "snapshot payload is not valid UTF-8". SnapshotService has already named the file (file 8), so this is a backstop.
        2. If `doc.dump(2).size() > kJsonMaxBytes` → `Io` ("snapshot would be N bytes; limit 1048576"); nothing written.
        3. `readLocked(id)`: Healthy → `fsync` file and directory, apply the manual promotion; Absent → write; Quarantined → write (the quarantine already happened inside `readLocked` and returned an error if the rename failed); Untouched → return its error.
        4. The parent rule from Technical Plan §2.
        5. Write HEAD when it differs.
        6. `pruneLocked(protectedIds ∪ {id})`.
        
        `WrittenNotDurable` on the snapshot or HEAD write → return `Io` "snapshot <short id> written, but its durability is not confirmed (<detail>); mutation refused". The file exists, so the next `put` verifies, `fsync`s, and reuses it.
    *   Manual promotion: when `trigger == Manual` and the existing document says `"auto"`, rewrite it with `trigger: "manual"` and `reason: {verb: "", subject: label}`, keeping `id`, `parent`, `createdAtUtc`, and `payload`.
    *   `scanLocked()`: `listDirectory`; `Failed` → `list()` returns `Io`. Group names by id; when `<id>.json` exists and reads Healthy or Untouched, skip `.bad-*` siblings of that id; several `.bad-*` files of one id produce one Corrupt row.
    *   `scanOneLocked()`: Untouched → `unsupported` health with `bestEffortMeta` of whatever parsed.
    *   `pruneLocked(keep)`: skip ids in `keep`; skip entirely when HEAD reads as an error (M1 note).
    *   `remove(id)`: unchanged logic, routed through the new classification.
*   **Why**: A, B, C, F, J, M2, B14, B15, B17, M6, M19, M20.

#### C. State store

##### 5. `daemon/include/devmgr/daemon/state_store.hpp` (Modify)

*   **Type / Scope**: Daemon library header.
*   **Proposed Changes**:
    *   `upsert`, `remove`, `replaceAll`, `setGuardSuspended`, and `setLastSysfsPath` return `WriteOutcome` (file 1). `NotWritten` means memory is unchanged; an unknown key in the last two is `NotWritten` with `Error::Code::NotFound`. `WrittenNotDurable` means memory equals the disk.
    *   `load()` doc comment: absent file → success with no entries; any other failure → error, file untouched, entries empty.
    *   Class comment: drop "corrupt file moved to state.json.bad and started empty".
*   **Why**: Goals 3 and 7, Q1 (D, G, K, B16).

##### 6. `daemon/src/state_store.cpp` (Modify)

*   **Type / Scope**: Daemon library.
*   **Proposed Changes**:
    *   `load()`: `readFileBounded(file, validation::kJsonMaxBytes)`. `Absent` → ok. `Failed` → `Io` (`ioFailureText("read state", file, err)`). `TooLarge` → `Io` ("state.json is N bytes; limit 1048576"). Bytes: parse; reject not-an-object, missing or non-array `entries`, `version` not exactly integer `1`, or any entry throwing in `entryFromJson`, each with `Io` naming the file and the reason. No `quarantineFile` call remains.
    *   `commit(std::vector<DisabledDeviceEntry> next)` (private, mutex held): serialize inside `try` (`json::type_error` → error); size above the limit → error; `atomicWriteFile`; `NotWritten` → return it with memory unchanged; otherwise `entries_ = std::move(next)` and return the outcome (`Durable` or `WrittenNotDurable`).
    *   Each mutator copies `entries_`, edits the copy, and calls `commit`. `setGuardSuspended`/`setLastSysfsPath` keep returning `NotFound` for an unknown key.
*   **Why**: D, G, K, B16, Q4.

#### D. Snapshot service, request processor, enforcement, startup

##### 7. `daemon/include/devmgr/daemon/snapshot_service.hpp` (Modify)

*   **Type / Scope**: Daemon library header.
*   **Proposed Changes**: `core::Result<core::SnapshotPayload> capturePayload() const`. Fix the `restore()` comment that says write-back failures abort (modprobe write failures are items).
*   **Why**: Goal 3 (I, M3).

##### 8. `daemon/src/snapshot_service.cpp` (Modify)

*   **Type / Scope**: Daemon library.
*   **Proposed Changes**:
    *   `capturePayload()`: `listDirectory(modprobeDir_)`. `Absent` → no files (keeps `MissingModprobeDirIsTolerated`). `Failed` → `Io` naming the directory. For each `devmgr-*.conf` name: invalid UTF-8 name → `Io` with the escaped name. `readFileBounded(path, kJsonMaxBytes)`: `Absent` → skip (deleted between list and read); `Failed`/`TooLarge` → `Io` naming the file; content not valid UTF-8 → `Io`: `"<escaped path> is not valid UTF-8; save it as UTF-8 and retry"`.
    *   `create()` and `diff()` propagate the capture error; `restore()` returns it before taking the safety snapshot.
    *   `restore()` calls `store_.put(pre, Auto, {SnapshotRestore, id}, now, {id})`. `replaceAll`: `NotWritten` aborts with memory unchanged; `WrittenNotDurable` finishes convergence, logs the outcome with `spdlog::warn`, and returns `Io` "restore of <short id> applied (safety snapshot <short id>), but state.json durability is not confirmed (<detail>)". No new restore item or action string is added.
    *   `reApplyOne`: adapt to `WriteOutcome` (`!outcome.toResult()` where it checked `!r`); behavior unchanged.
*   **Why**: H, I, J, K, M3.

##### 9. `daemon/src/request_processor.cpp` (Modify)

*   **Type / Scope**: Daemon library.
*   **Proposed Changes**:
    *   `applyDisable`: build the entry, then call `entryToJson(entry).dump()` inside `try`. On `json::type_error` → `Io` "device <escaped path> has a <field> that is not valid UTF-8; devmgr cannot record it", with no controller call (Q5). Mechanism and `lastDriver` are filled after the hardware call as today; the pre-check serializes the identity fields, which are the only ones read from the device. Then `setEnabled(false)` and `upsert`. On `NotWritten`, call `setEnabled(canonical, true, lastDriver)` and return `Io` "could not save state.json (<detail>); device re-enabled". If the re-enable also fails, the text says "… and re-enabling failed (<detail>); the device is disabled and not recorded" (B1).
    *   `applyEnable`: find the entry first (unchanged matching), call `setEnabled(true, hint)`, and return its error with the entry kept. Then `remove(key)`; on `NotWritten` return the Q2 text: "device enabled, but state.json could not be updated (<detail>); devmgr will disable it again on the next hotplug or restart unless you retry the enable after fixing the disk". The daemon logs the same text with `spdlog::warn`. Replace the comment at lines 97-98 with the new order and the reason.
    *   Both functions: `WrittenNotDurable` runs no rollback and returns `Io`: "device disabled and recorded, but state.json durability is not confirmed (<detail>)", or the same with "enabled and its record removed".
*   **Why**: B1, B11, Q2, Q5, goal 11.

##### 10. `daemon/src/enforcement_service.cpp` (Modify)

*   **Type / Scope**: Daemon library.
*   **Proposed Changes**:
    *   `maybeReapply(key, device)`: lock `applyMutex_` → `prober_.probe()` → re-read the entry by key from `store_` (stop if absent) → recompute `needsApply` from the re-read entry → guard → act → store writes. Every store write is now under the lock.
    *   `sweep()` and `onHotplug()` wrap their bodies in `try { … } catch (const std::exception& e) { spdlog::error(…); }` and a final `catch (...)`.
    *   Header comment: "never throws" is now enforced by the catch.
*   **Why**: B10, M4.

##### 11. `daemon/src/main.cpp` (Modify)

*   **Type / Scope**: Daemon entry point.
*   **Proposed Changes**: In `serve()`, construct `StateStore` and call `load()` **before** `createSystemBusConnection`/`createSessionBusConnection`. On error: `spdlog::critical("cannot load {}: {}; devmgrd will not start until it is fixed", path, message)` and `return 1`. Today a load error is a warning and the daemon continues.
*   **Why**: Q1 (G, N11).

#### E. Tests

##### 12. `tests/support/without_dac.hpp` (Create)

*   **Type / Scope**: Test helper, header-only, Linux.
*   **Proposed Changes**: `int runWithoutDac(const std::function<int()>& body)`. It forks; in the child it removes `CAP_DAC_OVERRIDE` and `CAP_DAC_READ_SEARCH` from the effective, permitted, and inheritable sets with `capget`/`capset` through `syscall` (no libcap). It then runs `body`, and `_exit`s with its result. The parent `waitpid`s and returns the child's exit code. As non-root the drop is a no-op and file modes already apply, so the same test runs on the host and in the root container. The child must not use gtest macros; it returns distinct non-zero codes per failed check.
*   **Why**: The test container runs as root (`Dockerfile`, no `USER`), and the production unit already drops these capabilities (M17). This makes permission tests real instead of skipped.

##### 13. `tests/fakes/fake_pal.hpp` (Modify)

*   **Type / Scope**: Test fake.
*   **Proposed Changes**: `std::deque<core::Error> setEnabledFailures;`. `setEnabled` records the call, then pops and returns the front error if the queue is not empty. This lets a test make the second call fail (the B1 rollback).
*   **Why**: B1 tests.

##### 14. `tests/fakes/fake_criticality_prober.hpp` (Modify)

*   **Type / Scope**: Test fake.
*   **Proposed Changes**: `std::function<void()> onProbe;` called at the start of `probe()` when set.
*   **Why**: B10 and M4 tests.

##### 15. `tests/unit/test_atomic_file.cpp` (Create) and `tests/CMakeLists.txt` (Modify)

*   **Type / Scope**: Unit tests; register the file in the Linux-only `target_sources` block next to `unit/test_snapshot_store.cpp`.
*   **Proposed Changes**:
    *   `readFileBounded`: absent; regular bytes; exactly at the limit and one byte over; a directory → `Failed`; a symlink loop → `Failed` (`ELOOP`); a symlink to `/proc/self/mem` → `Failed` from `read` (`EIO`, M5); a FIFO → `Failed` without blocking; mode 000 under `runWithoutDac` → `Failed` (`EACCES`).
    *   `listDirectory`: absent; a file in place of the directory → `Failed` (`ENOTDIR`).
    *   `atomicWriteFile`: `Durable` round trip; `<name>.tmp` as a directory → `NotWritten`, target unchanged, no stray tmp; directory path is a file → `NotWritten`.
    *   `quarantineFile`: rename into a read-only directory under `runWithoutDac` → error.
    *   `escapeForMessage`: invalid bytes and backslashes escaped; valid UTF-8 untouched.
    *   **UTF-8 boundary table (H):** RFC 3629 edges with the expected `isValidUtf8` result. Valid: empty, ASCII, `\0` (U+0000 is valid UTF-8), U+007F, U+0080, U+07FF, U+0800, U+FFFF, U+10000, U+10FFFF. Invalid: overlong forms (`C0 80`, `E0 80 80`, `F0 80 80 80`), surrogates `ED A0 80` and `ED BF BF`, above U+10FFFF (`F4 90 80 80`, `F5`–`FF` lead bytes), a lone continuation byte, and a sequence truncated at the end of the string.
    *   **Seeded property test (H, decided by author during reconciliation):** a fixed seed, about 10,000 in-memory inputs of 0–16 bytes, no I/O. Half are uniform random bytes. Half are built from lead bytes `0xC0`–`0xF4` followed by continuation bytes `0x80`–`0xBF`, with occasional wrong or missing continuations, so most inputs reach the multi-byte checks instead of failing on the first byte. For each input: (1) `isValidUtf8(x)` equals "`nlohmann::json(x).dump()` does not throw", which is the oracle production already uses; (2) `isValidUtf8(escapeForMessage(x))` is true; (3) no two distinct inputs produce the same escaped output, checked with a hash map from output to input. The inputs include literal `\xNN` text and backslashes, which is why the backslash itself is escaped. The failure message prints the seed and the input in hex.
    *   Snapshot `formatVersion` (B) stays a fixed table in `test_snapshot_store.cpp`: a random generator has no independent oracle there.
*   **Why**: Goal 3 and 7 primitives.

##### 16. `tests/unit/test_snapshot_store.cpp` (Modify)

*   **Type / Scope**: Unit tests. Existing tests keep passing except where noted.
*   **Proposed Changes** (new tests):
    *   **A**: delete the file HEAD names → `put` of the same payload rewrites it, `read(id)` succeeds, `list()` shows one row.
    *   **A2/B14**: corrupt that file → `put` quarantines and rewrites, `list()` shows one healthy row, and a restore by full id would find it (`read(id)` succeeds).
    *   **B15**: in both cases, the rewritten parent is not the id.
    *   **B**: version table: `1` ok; `2`, `4294967297`, `18446744073709551615` → unsupported and untouched; `0`, `-1` → corrupt; `1.5`, `"1"` → corrupt.
    *   **C**: payload whose document is one byte over the limit → `put` fails and writes nothing; an existing oversized file → `unsupported`, untouched, `read` returns `Io`.
    *   **F**: `<id>.json` as a directory, and mode 000 under `runWithoutDac` → `unsupported`, untouched, no `.bad-*`.
    *   **M19**: garbage HEAD → no history, not quarantined; HEAD as a directory → `put` fails.
    *   **M2**: auto then manual of the same payload → manual with label; then 21 autos → still present; manual then manual → first label kept.
    *   **J (store level)**: 21 autos with the oldest in `protectedIds` → oldest kept.
    *   **M6**: quarantine into a read-only directory under `runWithoutDac` → `put` fails and nothing is rewritten.
    *   **M20**: dedupe of an existing healthy file returns its id; content unchanged.
    *   Existing `FutureFormatVersionListedUnsupportedAndUntouched` stays; `TamperedSnapshotQuarantinedAndListedCorrupt` stays.
*   **Why**: Goals 1, 2, 4, 5, 9, 10.

##### 17. `tests/unit/test_state_store.cpp` (Modify)

*   **Type / Scope**: Unit tests.
*   **Proposed Changes**:
    *   Invert on purpose (B18): `CorruptFileIsMovedAsideAndStoreStartsEmpty` → `CorruptFileFailsLoadAndIsLeftInPlace`; `EntryLevelCorruptFileIsMovedAsideAndStoreStartsEmpty` → `EntryLevelCorruptFileFailsLoadAndIsLeftInPlace`; `NullEntriesArrayQuarantinesFile` → `NullEntriesArrayFailsLoad`; `SecondCorruptionDoesNotOverwriteFirstEvidence` → `FailedLoadNeverCreatesBadFiles`.
    *   New: **G** — mode 000 under `runWithoutDac`, and `state.json` as a directory → `load()` error, file untouched, no `.bad-*`. **Q4** — file over the limit → error. **version** — `"version": 2` → error. **D** — `state.json.tmp` as a directory → `upsert` fails, `entries()` unchanged; same for `remove`, `replaceAll`, `setGuardSuspended`, `setLastSysfsPath`.
*   **Why**: Goals 3 and 7, Q1, Q4.

##### 18. `tests/unit/test_snapshot_service.cpp` (Modify)

*   **Type / Scope**: Unit tests.
*   **Proposed Changes**:
    *   **H**: Latin-1 content → `create` fails naming the file; daemon objects still usable.
    *   **H (name)**: a `devmgr-\xe9.conf` file → error with `\xe9` escaped.
    *   **I**: `devmgr-a.conf` mode 000 under `runWithoutDac`, and as a symlink loop → `create` and `restore` fail; the real file is unchanged.
    *   **M3**: modprobe directory path is a regular file → `create` fails.
    *   **J**: 20 autos, restore the oldest → succeeds and its file still exists.
    *   **K**: `state.json.tmp` as a directory during restore → restore fails and `state_->entries()` equals the pre-restore list.
    *   `MissingModprobeDirIsTolerated` unchanged.
*   **Why**: H, I, J, K, M3.

##### 19. `tests/unit/test_request_processor.cpp` (Modify)

*   **Type / Scope**: Unit tests.
*   **Proposed Changes**:
    *   Rename `EnableDeletesEntryThenRebindsWithStoredHint` → `EnableRebindsWithStoredHintThenDeletesEntry`, same assertions.
    *   **B1**: snapshot deduplicates; `state.json.tmp` as a directory; disable → `Io`, two `setEnabled` calls (false, true), no entry; the message says "re-enabled". **B1 double failure**: as before plus `setEnabledFailures` failing the second call → the message says the device is disabled and not recorded.
    *   **B11**: entry present, `setEnabledFailures` fails the enable → error, entry kept. **Q2**: the enable succeeds, removal fails → `Io` with the Q2 text, device enabled, entry kept.
    *   **Q5**: device whose serial holds `\xff` → `Io`, zero `setEnabled` calls, no entry.
    *   **Capture refusal**: Latin-1 `devmgr-*.conf` → disable refused with `Io`, zero `setEnabled` calls (extends `UnwritableSnapshotDirBlocksMutationFailClosed`).
*   **Why**: Goals 6 and 8.

##### 20. `tests/unit/test_enforcement_service.cpp` (Modify)

*   **Type / Scope**: Unit tests.
*   **Proposed Changes**:
    *   **B10**: `onProbe` removes the entry → `onHotplug` makes no `setEnabled` call.
    *   **M4**: `onProbe` throws `std::runtime_error` → `onHotplug` and `sweep` do not throw, and the entry is unchanged.
*   **Why**: Goal 8, M4.

##### 21. `tests/ipc/test_ipc_round_trip.cpp` (Modify)

*   **Type / Scope**: IPC test (runs under `dbus-run-session`).
*   **Proposed Changes**: New test: write `{"garbage"` to `state/state.json`, fork-exec `devmgrd` with the fixture arguments, `waitpid` with a 10-second limit → non-zero exit. `org.devmgr.Manager1` was never owned: `NameHasOwner` is false after exit. The file is byte-identical, and no `.bad-*` exists.
*   **Why**: Q1 end to end, including the load-before-bus-name order.

##### 22. `cli/tests/test_cli.cpp` (Modify)

*   **Type / Scope**: CLI unit tests.
*   **Proposed Changes**: A parameterized case like `GenericIoFailureMapsToExitFive`, fed the new daemon texts as `Io` errors through `snapshot list`. Inputs: the B1 rollback text, the Q2 text, the Q5 text, the non-UTF-8 file text, the "not a regular file", "Permission denied", and "is N bytes; limit" texts, and the three "durability is not confirmed" texts. Each must map to exit 5, not 4.
*   **Why**: Goal 11, M13.

#### F. Specs and documents

##### 23. OpenSpec deltas (Create, through `/opsx:propose`)

*   **Type / Scope**: `openspec/changes/<change>/specs/{snapshot-store,snapshot-lifecycle,daemon-hardening}/spec.md`.
*   **Proposed Changes**:
    *   `snapshot-store`: MODIFIED "Hash-dedupe on unchanged state" (verified file only; manual promotion), "Content-hash identity and integrity check" (only fully read bytes; unreadable/oversized → `unsupported`, untouched; one row per id), "Pruning policy" (protected ids), "Linear history via parent chain and HEAD" (no self-parent; HEAD never quarantined), and "Snapshot file format v1" (strict version rule; equal size limit).
    *   `snapshot-lifecycle`: MODIFIED "Automatic snapshot before every mutating verb" (capture errors refuse; disable rollback; enable order and Q2), "Restore takes its own safety snapshot" (the source survives).
    *   `daemon-hardening`: ADDED "Store I/O results are classified" and "No exception crosses a store or thread boundary"; ADDED "Unloadable state stops the daemon" (Q1).
*   **Why**: Goal 1 of the brief: the contract lives in the specs.

##### 24. `docs/COMPATIBILITY-POLICY.md` (Modify)

*   **Type / Scope**: Documentation.
*   **Proposed Changes**: §2 "reject-forward rule": versions compared without narrowing; `unsupported` also means "present but unreadable or oversized; untouched". Downgrade note: 0.6 quarantines files this version leaves in place.
*   **Why**: B, B17.

##### 25. `README.md`, `BETA-TESTING.md`, `docs/RELEASE-NOTES-TEMPLATE.md` (Modify)

*   **Type / Scope**: User documentation.
*   **Proposed Changes**:
    *   Q3 entry in each restore-limits list.
    *   `README.md`: new troubleshooting entry "devmgrd will not start: cannot load state.json". Read the reason with `journalctl -u devmgrd` (systemd) or the daemon log (OpenRC). For a permission error, fix the owner/mode. For an invalid file, moving it aside starts devmgr with no recorded disables, so restore a known-good copy instead if one exists.
    *   `docs/RELEASE-NOTES-TEMPLATE.md`: the behavior changes listed under Rollout.
*   **Why**: Q1, Q3.

### Verification Plan

*   **Compilation/Build**: `cmake --build build -j24` and the no-sdbus tree `cmake --build build/nosdbus -j24`.
*   **Unit Tests**: `ctest --test-dir build --output-on-failure` on the host (non-root), then the container gate as root: `docker compose -f test/docker-compose.yml build unit && docker compose -f test/docker-compose.yml run --rm unit`. Build first, because the compose service has no volume mount and reports stale results otherwise. Running both proves `runWithoutDac` works as root and as a normal user.
*   **Static Analysis & Linting**: `scripts/check-format.sh --container` (clang-format 18), and the CI clang-tidy command inside the unit container (`.github/workflows/ci.yml`, "Static analysis").
*   **Test Coverage Requirement**: every ID in the Problem section has a named test above. Before the fix, each new test except those for new API (`readFileBounded`, `WriteOutcome`) must fail on the current code. For behavior tests, write the test first and record the failure.
*   **E2E/Integration**: `ctest --test-dir build -R devmgr_ipc` (file 21). Manual on the OpenRC host: CUJ 1 (chown a snapshot to another user), CUJ 4 (Latin-1 `devmgr-*.conf`), and Q1 (`chmod 000 /var/lib/devmgrd/state.json` → `rc-service devmgrd start` fails and logs the path; restore the mode → starts).
*   **Not tested, stated**: the `WrittenNotDurable` branch (only a failing directory `fsync` reaches it, and no root-safe way to cause one without a production hook was found), and `fsync` ordering under power loss.

--------------------------------------------------------------------------------

*Drafted with EGM*
