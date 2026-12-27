# Recovery Contract for devmgrd

* **Author:** cristianfritis
* **Date:** 2026-12-01
* **Working name:** `hardening-fuzz-recovery` (a name such as `daemon-recovery-contract` would fit the narrowed scope better)
* **Status:** Goldfish pass 1 done (7/7 lenses completed; 20 Blockers, 28 Majors, 11 Nits). Full report: `goldfish_brainstorm_report.md`. Decisions closed by the author on 2026-12-01 (see Key Decisions). Next: specify and implement slice 1a.

## Overview

`devmgrd` is the privileged daemon that disables devices, loads modules, and restores snapshots. Its rule is that no change happens without a way back. Today that rule breaks when a file cannot be read, a write fails, or the process dies partway through.

This work defines what the daemon must do in those cases, fixes the code that does otherwise, and adds repeatable failure tests. It is prevention before a stable release. No user incident is known. The people who benefit are Linux users of the GUI, TUI, and CLI.

Three outcomes must become impossible:

1. Hardware left disabled or broken with no usable record or snapshot to return to.
2. An interrupted restore that the user cannot see or resume.
3. An unexpected file encoding that escapes as an exception instead of a `Result` error.

## Analysis

### Evidence

"Ran" means a probe linked against the current daemon sources showed the behavior, except for the second half of H, which used a built daemon on a private bus. "Read" means it was inferred from the code.

| ID | Condition | Observed behavior | Basis |
|---|---|---|---|
| A | `HEAD` names a missing or corrupt file and the payload is unchanged | `put()` returns OK with no usable snapshot | Ran |
| B | `formatVersion` is 4294967297 | Accepted as version 1 after truncation to `int` | Ran |
| C | Payload over 1 MiB | Written successfully, then quarantined as corrupt on first read | Ran |
| D | Saving `state.json` fails | Returns an error, but memory has already changed | Ran |
| D2 | Disabling a device | Hardware changes before the record is written | Read |
| E | Few file descriptors left during `list()` | Mass quarantine did **not** reproduce with one descriptor free | Ran, not reproduced |
| F | Valid snapshot, permission denied | Quarantined as corrupt | Ran |
| G | Valid `state.json`, permission denied | Load reports OK with zero entries and quarantines the file | Ran |
| H | Latin-1 byte in a `devmgr-*.conf` file | `put()` throws; the D-Bus call returns a generic error; **the daemon stays alive** | Ran |
| I | Unreadable `devmgr-*.conf` file | Captured as empty with OK; restoring that snapshot **truncates the real file** (12 bytes to 0) | Ran |
| J | Restoring the oldest of 20 automatic snapshots | The safety snapshot triggers pruning, which **deletes the snapshot being restored** | Ran |
| K | Restore when saving `state.json` fails | Returns an error, but memory already holds the restored entries | Ran |
| L | Process killed during restore | Nothing on disk says a restore was in progress | Read |

The second half of H was repeated on a daemon rebuilt on 2026-12-01 from the current tree: same error, and the daemon stayed alive.

### What is wrong or missing in the proposed contract

1. **Quarantine can still lose disables.** The rule allows quarantining a `state.json` that was read in full and is invalid. The daemon would then start with zero entries, and on the next start the file is simply absent, which looks like a first run. That is harm 1 again. Proposed fix: leave an invalid `state.json` in place and stay degraded. Move it aside only when a successful restore replaces it.

2. **"Too large" conflicts with "read in full".** An oversized snapshot is rejected before it is read, so the rule forbids quarantining it. Proposed fix: report it as unusable and leave it untouched. The current behavior quarantines it.

3. **"A failed save leaves memory unchanged" has one exception.** `atomicWriteFile` can fail on the directory `fsync` *after* the rename. The disk then holds the new state, so keeping the old state in memory creates the mismatch the rule forbids. The write helper must separate "not written" from "written, durability unknown". In the second case, memory follows the disk and the caller still gets an error.

4. **Persisting intent as an ordinary entry does not work.** An entry written first would be applied by the startup sweep after a crash. *Correction from review (B12):* the mechanism and the bound driver **are** readable before the call, but after an unbind "no driver" is ambiguous, so a disable intent cannot be completed from hardware alone.

5. **Byte-safe capture conflicts with format v1.** JSON strings must be UTF-8. An optional field inside `payload` is not compatible: a 0.6 daemon drops the unknown field, recomputes a different hash, and quarantines the snapshot. Encoding the bytes in the existing value is worse: an older daemon would write the encoded text into `/etc/modprobe.d`.

6. **H is narrower in one way and wider in another.** Only `devmgr-*.conf` *content* is captured, so a Latin-1 vendor file is not affected. *Correction from review (M4):* device strings such as `serial` and file *names* also reach `dump()`. `save()` would throw after the hardware changed, and a throw on the hotplug thread terminates the daemon.

7. **"No D-Bus change" limits visibility.** Without an additive property, clients can learn about a pending restore only from error text. `docs/COMPATIBILITY-POLICY.md` permits a read-only property in ApiVersion 5, but this brief treats the current API as fixed.

8. **Detection is on demand after a reboot.** The systemd unit is bus-activated with no `[Install]` section. *Correction from review (M25):* after a crash, `Restart=on-failure` restarts and sweeps at once; OpenRC starts the daemon unsupervised.

9. **A full disk blocks restore.** The journal, the safety snapshot, and `state.json` all need space. Restore must refuse before changing anything and say why.

10. **Permission tests need care as root.** The test container runs as root, and one test already skips for this reason. *Correction from review (M17):* the shipped unit keeps only `CAP_SYS_MODULE`, so the production daemon **does** obey file modes. F, G, and I follow from an ordinary ownership mistake, and tests can reproduce them by dropping `CAP_DAC_OVERRIDE` with `capset` in a forked child.

### Central trade-off and proposed resolution

The apparent trade-off is crash safety against a step-by-step transaction log. It can be avoided. Snapshots are named by content hash, so a restore journal needs only two ids: the **source** snapshot and the **safety** snapshot. Together they contain the target and the original state, so every step can be recomputed and repeated. Tracking the remaining steps adds a state that can itself be wrong.

**Ideal result:** after any failure, either the old state or the new state is recorded, or a small file says exactly which operation did not finish and how to resume it.

### Strongest argument against doing this

The software is in beta, no incident is known, and several cases need failing disks or wrong permissions. The store fixes (A, B, C, D, F, G, H, I, K) and the pruning fix (J) are local changes. The journal (D2, L) adds a new on-disk file, startup logic, and a blocked mode. If effort must be cut, the journal is the part to postpone. Doing so leaves outcome 2, and the crash part of outcome 1, unmet.

## Goals vs. Non-Goals

**In-Scope Goals**

* **Read classification.** One helper returns absent, bytes, too large, or I/O error. Only bytes that were read in full and failed validation count as corrupt. `state.json`, `HEAD`, snapshots, and captured modprobe files all use it. (F, G, I)
* **Degraded mode.** If `state.json` is unreadable or invalid, reads that do not depend on it keep working. Mutating verbs and snapshot creation refuse, enforcement does not run, and `ListDisabledDevices` returns an error instead of an empty list. (G)
* **Honest `put()`.** Deduplication, and reuse of an existing file, require reading and verifying that file. Missing: write it again. Corrupt: quarantine, then write again. Unreadable: return an error. (A)
* **Same limit both ways.** Check the final serialized size before writing. (C)
* **Strict version check.** Compare without narrowing. Above the known version is unsupported and untouched; below 1 is invalid. (B)
* **Staged state changes.** Build the new entries, save, then swap them into memory. (D, K)
* **No escaping exceptions.** JSON and directory iteration failures become `Result` errors. (H)
* **Operation journal.** One small file, written before mutation and removed after completion:
  * *Restore:* source id and safety id. Pruning and delete must not remove either while pending. Resuming reuses the recorded safety id and never replaces it. (J, L)
  * *Disable:* device key and path. After a crash, the daemon compares the journal with the hardware: if disabled, it completes the record; if not, it drops the intent. It does not disable anything on its own. (D2)
* **Resume by the user.** While a restore is pending, other mutating verbs refuse with an error naming the snapshot. Calling `SnapshotRestore` with the same id resumes it. The daemon does not resume by itself.
* **Spec updates.** `snapshot-store`, `snapshot-lifecycle`, and `daemon-hardening`.

**Out-of-Scope Non-Goals**

* Long-running fuzzing, fuzzing over D-Bus, and libFuzzer.
* Defense against a malicious root user.
* A database, new heavy dependencies, or snapshot format v2.
* Changes to existing D-Bus verbs, signatures, or error names.
* Undoing module load/unload or manual driver bind/unbind. These write no state entry, so a snapshot does not capture them today.
* Automatic rollback and boot-time recovery.

**Evidence of completion**

1. The recovery contract and quarantine rules are in the specs.
2. Deterministic tests fail on today's code and pass afterward for A, B, C, D, D2, F, G, H, I, J, K, and L. E gets a test only if a reproducible case is found.
3. Faults need no production test hook: a directory in place of `<file>.tmp` forces a write failure (the technique probe K used), a forked child drops privileges for permission errors, and a fake controller exits the child process to simulate a kill. Kill points between file writes that a fake cannot reach must be listed as untested or given a seam in the design.
4. *(Updated 2026-12-01, reconciliation with `design_draft.md`.)* One seeded property test, with no new dependency, covers UTF-8 validation and error-text escaping (H), against `nlohmann::json::dump()` as the oracle, plus a fixed RFC 3629 boundary table. Snapshot version parsing (B) uses a fixed table of edge cases, because a random generator has no independent oracle there.
5. The full existing suite passes, except four `test_state_store.cpp` tests (lines 80-129) that assert the move-aside behavior this change forbids. They are inverted on purpose (B18). The new tests add only a few seconds.

## Alternatives Weighed

* **libFuzzer on the validators and `snapshot_json`.** Rejected by author: the daemon accepts no JSON over D-Bus and, in the adaptor, only serializes with `snapshot_json`. Crash-only fuzzing would not detect A, C, D, F, or G.
* **Continuous or D-Bus fuzzing.** Rejected by author: out of scope.
* **SQLite or another database.** Rejected by author: keep the JSON stores and avoid heavy dependencies.
* **Quarantine on any read failure (current behavior).** Rejected by author: permission and system errors say nothing about the content.
* **Journal with a list of remaining steps.** Rejected by author in favor of source id plus safety id, because all steps can be recomputed.
* **Intent stored as a `state.json` entry.** Not proposed: required fields are unknown before the hardware call, and the sweep would apply it after a crash.
* **Refuse to start when `state.json` is unreadable.** Allowed by the author, not proposed: `Restart=on-failure` would retry, and clients would see only an unavailable daemon instead of the reason.
* **Snapshot format v2, or an optional field, with encoded bytes.** Rejected by author: format v1 and its hashes stay readable by 0.6.
* **Additive D-Bus property for pending recovery (ApiVersion 5).** Deferred by author to a later change.
* **Quarantining an invalid `state.json`.** Rejected by author: the next start would look like a first run and silently lose disables.
* **Tests only, no contract.** Rejected by author: they would freeze current behavior.

## Key Decisions & Staging for Next Steps

**Settled by the author**

* Contract first; a seeded property test only for H (UTF-8 and escaping), and a fixed edge-case table for B. *(Updated 2026-12-01 during draft reconciliation.)*
* Quarantine only after a complete read and failed validation.
* Memory changes only after persistence succeeds, subject to the exception in Analysis item 3.
* The source snapshot survives until the restore completes.
* A pending restore is detected on start and resumed idempotently on request.

* A non-UTF-8 `devmgr-*.conf` is refused with a `Result` error naming the file. Format v1 does not change.
* An invalid or unreadable `state.json` stays in place. The daemon enters degraded mode and blocks mutations.
* The restore journal holds `{source_id, safety_id}`. Both ids are protected from pruning.
* D-Bus is frozen for this change. A pending restore is reported through the error text of the first attempted mutation.
* I, J, and K are in scope, split across the two slices.

**Closed after Goldfish pass 1**

* **Crash recovery uses the commit-point order (B20), not a journal.** The restore order becomes capture, safety snapshot, modprobe write-back, re-enable, `replaceAll`, re-apply. No new state file, so B2, B4, and 0.6 compatibility stop being risks. The author accepts that an interrupted restore is not shown in the UI. In return, calling `SnapshotRestore` again with the same id must converge from any crash point. That includes a mixed *set* of `devmgr-*.conf` files: each file is written atomically, so none is torn, but some may already match the target. Leftover `devmgr-*.conf.tmp` files are removed. Residual: the rerun takes a new safety snapshot of the mixed state, so the first safety snapshot is the real undo and its retention matters (M1).
* **No disable journal.** If saving `state.json` fails after a disable, the device is re-enabled at once (B1). If that rollback also fails, the error names both failures. A reboot resets the runtime sysfs state.
* **The client change for B13 is in scope, in slice 1b.** The GUI/TUI facade must tell "daemon answered with a degraded-state error" apart from "daemon unreachable", and show the reason and the fix. The D-Bus contract does not change.
* **The split is 1a / 1b / 2.** Slice 1a also includes **B11** (enable removes the entry only after the hardware change succeeds) and **M2** (a manual snapshot must not end up as a prunable automatic one).
* **Open decision 1 (B7): refuse every new restore while degraded.**
* **Open decision 3 (B17): unreadable or oversized snapshots report the existing `unsupported` health, with the reason in the error.**
* **Open decision 2 (sweep during a restore):** no longer applies, since no restore stays pending.

### Goldfish pass 1: what changes

**The store fixes hold. The journal does not, as written.** Findings that change the plan:

* **B1:** build-save-swap alone makes a failed disable *worse*. Today the entry survives in memory; afterward the device is disabled with no record anywhere. A failed save after a disable must re-enable the device in the same slice.
* **B3:** J cannot be fixed by the journal. `put()` prunes (`snapshot_store.cpp:203`) before it returns the safety id. Protected ids must be an argument to `put()` or pruning, which moves J to slice 1.
* **B2, B4:** a pending restore has no exit except success. A stale journal can replay old state after a downgrade to 0.6, after power loss, or over manual edits. `SnapshotRestore(safety_id)` must be accepted as the rollback.
* **B8:** resume must take the pre-restore state from the safety snapshot. A live capture after `replaceAll` would re-enable nothing.
* **B10, B11, M2:** three existing paths break the headline rule with no fault injected: a hotplug enforcement race (`enforcement_service.cpp:54` to `:83`), enable removing the record before touching hardware, and a manual snapshot deduplicating onto a prunable automatic one.
* **B13:** degraded mode, as specified, disables Restore in the shipped GUI and TUI. The facade treats a `ListDisabledDevices` error as "daemon unreachable" (`application_facade.cpp:45-50`; `backend_wording.cpp` maps `Io` to Unreachable). Verified by the parent session.
* **B14, B15:** "quarantine, then write again" produces two rows with one id, and rewriting a missing HEAD snapshot makes it its own parent.
* **B20, zoom-out lens only:** make the `state.json` write the commit point instead of adding a journal. The new order is capture, safety snapshot, modprobe write-back, re-enable, `replaceAll`, re-apply. A crash before `replaceAll` leaves the old state for the startup sweep, and a crash after it leaves the new one. It needs no new file. Its cost: a crash can leave modprobe files mixed, and nothing tells the user a restore was interrupted.

**Strongest case against (report, last section):** the journal is a second state machine in a privileged daemon, and its blocked states can remove the user's ability to re-enable a device. The case applies to slice 2 and degraded mode, not to the store fixes.

**Proposed staging (revised after review)**

1. **Slice 1a, local fixes, no new mode, no new file:** A, B, C, D with re-enable on failed save (B1), enable removes its entry only after hardware succeeds (B11), manual snapshots never become prunable automatic ones (M2), F, H including serials and names (M4), I and directory errors (M3), J by passing protected ids to pruning (B3), K, the enforcement re-check under the lock (B10), one row per id and the parent rule (B14, B15), three-valued writes (B16), and a `Result` from quarantine (M6).
2. **Slice 1b, degraded mode:** G, with the client change that separates "answered with an error" from "unreachable" (B13), a verb-by-state table (M12), and a compatibility ruling for `ListDisabledDevices` (M16).
3. **Slice 2, crash recovery:** the commit-point order (B20), idempotent rerun of `SnapshotRestore`, and cleanup of leftover `.tmp` files.

Slice 1a can ship alone and covers most of the real exposure (see M17).
