# Goldfish Brainstorm Report

**Target:** `concepts_brief.md` (recovery contract for `devmgrd`)
**Mode:** BRAINSTORM
**Date:** 2026-12-01

## How to read this report

* **Nothing was built or run in this review.** All evidence comes from reading code. No probe in the brief was rerun.
* **V** = verified: the cited code shows it. **I** = inferred: depends on kernel, library, or timing behavior, or on code that does not exist yet. **V/I** = the code path is verified and the consequence is inferred.
* **[S]** = the synthesizer also read the main cited code and confirms the path. Without [S], the finding rests on the reviewer's reading.
* **Severity is the highest any reviewer gave.** Lower ratings are listed beside it and are not averaged.
* Reviewers received only the concept, the brief, the sources, and their persona. They did **not** receive the 8 questions. The direct answers are the synthesizer's, built from their findings and its own reading.
* Reviewers did not see each other's reports. A "conflict" below is a difference between independent recommendations, not a debate. All are the same kind of model reading the same files, so agreement is not independent proof.
* Brief line numbers were normalized to the current file. Some reviewer citations were off by a few lines.

Paths: `store` = `daemon/src/snapshot_store.cpp`, `svc` = `daemon/src/snapshot_service.cpp`, `state` = `daemon/src/state_store.cpp`, `atomic` = `daemon/src/atomic_file.cpp`, `rp` = `daemon/src/request_processor.cpp`, `enf` = `daemon/src/enforcement_service.cpp`, `main` = `daemon/src/main.cpp`, `adaptor` = `daemon/src/manager_adaptor.cpp`, `probe` = `daemon/src/sysfs_device_probe.cpp`, `ctl` = `platform/linux/src/sysfs_device_controller.cpp`, `facade` = `app/src/application_facade.cpp`, `policy` = `docs/COMPATIBILITY-POLICY.md`, `brief` = `concepts_brief.md`.

Lenses: DES = egm-design, CBD = egm-codebase-details, ZO = egm-zoom-out, CMP = egm-comprehension, IR = egm-implementation-readiness, STR = egm-structural, INV = egm-inventive-catalyst, SYN = synthesizer (not an independent lens).

## Reviewer Status

| Reviewer | Status | Attempts |
| --- | --- | --- |
| `egm-design` | completed | 1 |
| `egm-codebase-details` | completed | 1 |
| `egm-zoom-out` | completed | 1 |
| `egm-comprehension` | completed | 1 |
| `egm-implementation-readiness` | completed | 1 |
| `egm-structural` | completed | 1 |
| `egm-inventive-catalyst` | completed | 1 |

**Deduplicated findings:** 20 Blockers, 28 Majors, 11 Nits.

## Summary

1. **Slice 1 cannot ship alone as written.** Staged saves remove the in-memory record that today survives a failed save after a disable (B1).
2. **The journal does not fix J.** `put()` prunes before it returns the id the journal needs (B3).
3. **A pending restore can lock the daemon permanently** (B2), and a stale journal can overwrite newer state (B4).
4. **`{source_id, safety_id}` is enough only with rules the brief does not state** (B4, B6, B8). It cannot describe a restore from degraded mode (B7) or a disable (B12).
5. **Existing paths outside the A-L table violate the headline sentence:** the hotplug race (B10), enable and failed re-enable (B11), manual-onto-auto dedupe (M2).
6. **Degraded mode as specified disables Restore in the shipped GUI and TUI** (B13).
7. The main open design choice is whether the journal is needed at all (B20, B12).

---

## Blockers

### B1. Slice 1 alone makes a failed disable worse
* **Lens:** DES, CBD, ZO (Blocker). IR and STR raise the undefined live-failure path inside other blockers.
* **Section:** Staged state changes (85); staging (150-153).
* **Evidence (V/I, [S]):** `applyDisable` changes hardware at `rp:87`, then calls `upsert` at `rp:93`. Today `upsert` adds to memory before saving (`state:63-64`), so after a failed save the running daemon still lists the device and keeps `lastDriver`. With build-save-swap there is no record in memory or on disk while the device is disabled. That is outcome 1 from one write error.
* **Recommendation:** In the same slice, on "not written", re-enable using the returned driver and report both results. Do not undo on "written, durability unknown". Define what happens if the re-enable fails too.

### B2. A pending restore has no exit except success
* **Lens:** all seven (Blocker).
* **Section:** Resume by the user (90); journal (87-88).
* **Evidence (V/I, [S]):** Restore starts with `store_.read(id)` (`svc:115`). If the source is corrupt, unreadable, unsupported, or missing, resume always fails while every other mutation is refused. No verb can abort (`adaptor:38-117`). The undo the product recommends, restoring the safety id (`core/src/snapshot_presentation.cpp:98-121`, `snapshot-lifecycle` spec 42-47), would also be refused. Unprivileged `SnapshotList` can quarantine a damaged source (`rp:225-227`, `store:274-275`).
* **Recommendation:** Accept two ids while pending: `source_id` resumes, `safety_id` rolls back and then clears the journal. Refuse any other id and name both. Clear the journal if the first state write reports "not written". Document a manual procedure for when both ids are unusable.

### B3. The journal cannot pin the source in time
* **Lens:** DES, STR (Blocker). CBD, IR, INV (Major). ZO says move J to slice 1.
* **Section:** Journal (88); J; staging (150-151).
* **Evidence (V, [S]):** `put()` prunes at `store:203` before returning the id at `store:204`. `ISnapshotStore::put` has no pin argument (`snapshot_store.hpp:27-30`). Brief line 74 calls the J fix local, and line 151 stages it with the journal.
* **Recommendation:** Pass protected ids to `put()`, or make pruning a separate call after the operation. J then needs no journal and moves to slice 1. For the journal, an alternative is to compute the content hash first and journal both ids before `put()`.

### B4. A stale journal, or edits made after the crash, can destroy newer state
* **Lens:** DES, IR (Blocker); STR and CBD inside blockers; ZO, CMP, INV (Major).
* **Section:** "Resuming reuses the recorded safety id and never replaces it" (88).
* **Evidence (V/I, [S]):**
  * A 0.6 daemon ignores the journal, accepts mutations, and can prune or delete either id (`store:207-220`, `295-312`). After re-upgrade, resume replays the old target over newer state. `policy:167-170` supports downgrade.
  * Existing `fs::remove` calls have no directory fsync (`store:218`, `309`; `svc:147`). A removed journal could reappear after power loss (I).
  * An administrator can edit `devmgr-*.conf` while pending. No product code writes those files outside restore, so manual edits are how they normally change. Resume overwrites the edit, which is in neither snapshot.
* **Recommendation:** Before resuming, compare live state with source, safety, and the mixtures a partial restore can produce, ignoring `guard_suspended` and `last_sysfs_path`. Otherwise take one *additional* snapshot and keep the recorded safety id, or refuse. Fsync the directory after unlink, before reporting success.

### B5. The journal's format, location, and own failures are unspecified
* **Lens:** DES, STR, IR (Blocker); CBD inside blockers; CMP, INV (Major); ZO (Nit, location).
* **Section:** Read classification (80) omits the journal; journal (87-89).
* **Evidence (V, [S]):** The concept says `{source_id, safety_id}`, and the brief also stores a disable record in the same file. There is no version, kind, size cap, or rule for an unreadable or invalid journal. Any `*.json` under `snapshots/` is parsed as a snapshot and quarantined, by 0.6 too (`store:228-230`, `268-269`).
* **Recommendation:** Put it in the state directory root. Use `{version, kind, ...}` and validate ids as lowercase hex, because they become file names. Unreadable, invalid, or newer means "pending, details unknown", never "absent". Never write over an unresolved record.

### B6. "Completion" is undefined
* **Lens:** STR (Blocker); CBD, ZO inside blockers; DES, CMP, IR, INV (Major).
* **Section:** "removed after completion" (87).
* **Evidence (V, [S]):** Failed modprobe writes, failed re-enables, absent devices, and guard refusals are items in a successful reply (`svc:146-160`, `172-183`, `236-256`; `snapshot-ipc` spec 36, 42-44). `snapshot_service.hpp:47-48` says write-back failures abort, which is false for modprobe. Clearing on return hides misalignment. Waiting for every item to be ok lets one guard refusal block the daemon forever.
* **Recommendation:** Define a predicate per item class. Mostly shared ground: not-written `replaceAll` clears, guard-refused and device-absent clear, modprobe write failure keeps. Failed hardware re-enable is disputed (Conflict 6).

### B7. Open decision 1 contradicts the safety rule and can cause outcome 1
* **Lens:** DES, CBD, CMP, IR, STR (Blocker). ZO, INV (Major).
* **Section:** Open decision 1 (144).
* **Evidence (V/I, [S]):** After a failed load, memory holds no entries (`state:21`), and capture reads memory (`svc:67`), so the safety snapshot would be empty. `reEnableRemoved` walks `pre.entries` (`svc:169`), so a device in the damaged file but not in the target is neither re-enabled nor recorded. Clients print `safetySnapshotId` unconditionally (`cli/src/cli.cpp:268-270`). Renaming the invalid file aside first leaves a window that looks like a first run.
* **Recommendation:** Refuse a *new* restore in every degraded case in this change. If allowed later, preserve the file by copy or hard link before replacing it, represent "no prior state" explicitly, and report devices that may remain disabled. INV offers the fullest design for the allow option.

### B8. Resume must not recompute `pre` from live state
* **Lens:** CBD (Blocker); CMP, INV inside blockers; IR (Major).
* **Section:** Central trade-off (68); Resume (90).
* **Evidence (V/I, [S]):** `restore()` takes `pre` from a live capture (`svc:118`). After `replaceAll` (`svc:130`) live entries equal the target, so a recapturing resume re-enables nothing, and devices stay disabled with no entry. `writeBackModprobe` skips files where `pre` equals the target (`svc:155`) without reading the real file.
* **Recommendation:** Specify it: `pre` is the safety payload for re-enable and modprobe removal; the "already equal, skip" check reads disk; progress is never inferred from a hash of `state.json`.

### B9. The preview can say "nothing would change" during a pending restore
* **Lens:** CMP (Blocker). Others did not raise it.
* **Section:** Resume (90); visibility (137).
* **Evidence (V/I, [S]):** After a kill following `svc:132`, the live payload can equal the source. The diff compares payloads, never hardware (`svc:99-108`, `core/src/snapshot_diff.cpp:166-171`), so the preview prints "This snapshot already matches the current state; nothing would change." (`snapshot_presentation.cpp:56-57`). The user cancels and hardware stays unconverged.
* **Recommendation:** While pending, `SnapshotDiff(id, "")` fails with the pending text, or diffs source against safety. Choose one.

### B10. Hotplug enforcement can disable a device after its entry is gone
* **Lens:** DES, CBD, STR, INV (Blocker). ZO, IR (Major).
* **Section:** Not in the A-L table; outcome 1; open decision 2 (145).
* **Evidence (V/I, [S]):** `onHotplug` copies the entry at `enf:54`, and `maybeReapply` takes `applyMutex_` only at `enf:83`. Nothing re-reads the entry before the hardware call at `enf:84`. If an enable or restore removes the entry in between, the device is disabled with no record and no fault. `setGuardSuspended` at `enf:78` writes outside the mutex. No one reproduced the interleaving.
* **Recommendation:** Take the mutex first, re-read the entry by key, stop if absent, then probe and act. Put every enforcement write under it. Slice 1.

### B11. Enable and failed re-enable leave hardware disabled without a record
* **Lens:** DES, CMP, CBD, STR, INV (Blocker). IR (Major). ZO (Nit: narrow the sentence).
* **Section:** Journal covers restore and disable only (87-89).
* **Evidence (V/I, [S]):** `applyEnable` removes and saves the entry (`rp:114`) before touching hardware (`rp:119`), deliberately (`rp:97-98`). A kill or controller error leaves the device disabled, with no entry and no driver hint. In restore, `replaceAll` drops the entry (`svc:130`) and a failed re-enable is an item in a successful reply (`svc:179-183`).
* **Mitigation that exists:** the pre-verb or safety snapshot normally still holds the entry, until pruned. Restoring it brings back the record and the hint but also re-applies the disable. Nothing tells the user it is needed.
* **Recommendation:** Journal enable, or remove the record only after hardware confirms, or state an accepted exception with the recovery step. Add evidence rows.

### B12. Disable intent `{key, path}` cannot complete the record
* **Lens:** ZO, IR, STR (Blocker). DES, CBD, CMP, INV (Major).
* **Section:** Journal (89); Analysis item 4 (52).
* **Evidence (V/I, [S]):** After an unbind the driver link is gone (I), so `lastDriver` is lost (`ctl:60-67`). An unbind with nothing bound is a successful no-op (`ctl:63`), so "already unbound" looks like "we unbound it". Item 4's premise is wrong: the mechanism (`ctl:113-114`) and the driver (`ctl:43-50`, `probe:42-46`) are readable before the call. A live save failure leaves an intent the next operation would overwrite (IR).
* **Recommendation:** Either drop the disable journal (Conflict 1), or journal the full proposed entry plus the prior hardware state, reconcile before the sweep (`main:116`), and use three results: disabled, enabled, cannot tell. Keep the intent on "cannot tell".

### B13. Degraded mode disables Restore in the shipped GUI and TUI
* **Lens:** CMP, IR, CBD (Blocker). DES, STR, INV (Major). ZO reads the same code as already handled (Conflict 7).
* **Section:** Degraded mode (81); outcome 2.
* **Evidence (V, [S]; user-visible flapping I):** A `ListDisabledDevices` error is recorded as daemon unavailability (`facade:45-50`, `389-398`). Io maps to Unreachable (`core/src/backend_wording.cpp:13-23`). The GUI then disables Restore and the other daemon verbs (`gui/src/main_window.cpp:1240-1275`), and the TUI refuses them (`tui/src/tui_app.cpp:320-327`). A later successful `SnapshotList` clears the flag (`facade:374`), so it flips. The new enumeration is applied without the disabled overlay (`facade:56`) while the text says "showing the previous result" (`facade:53`).
* **Recommendation:** Put the client fix in scope (separate "answered with an error" from "unreachable"), or state that the CLI is the only recovery route. Add `backend-availability` to the spec list either way. The brief rejected "refuse to start" (118) because clients would see an unavailable daemon; this design produces the same view.

### B14. "Quarantine, then write again" creates two rows with one id
* **Lens:** CMP, CBD, INV (Blocker). DES, IR, STR (Major).
* **Section:** Honest `put()` (82).
* **Evidence (V/I, [S]):** `<id>.json` and `<id>.json.bad-*` both list under the same id (`store:57`, `82-84`, `262-269`). On the HEAD chain, `byId.emplace` keeps whichever the directory returned first and the other is dropped (`store:93`, `109-110`). If the corrupt row wins, the GUI and TUI refuse restore (`app/src/snapshots_vm.cpp:467`) and pruning skips it (`store:212`). Off-chain, both rows appear and the CLI reports even a full id as ambiguous (`cli/src/cli.cpp:168-181`). Possible today; the fix makes it the normal repair path.
* **Recommendation:** One row per id, healthy wins in list, order, and prune. Amend the `snapshot-store` spec. Test CLI restore by full id after a rewrite.

### B15. "Missing: write it again" makes a snapshot its own parent
* **Lens:** CBD (Blocker). DES, ZO, IR, STR (Major).
* **Section:** Honest `put()` (82), case A.
* **Evidence (V/I, [S]):** In case A, HEAD equals the id being written, and a new document takes `parent = HEAD` (`store:192`). Deleting it sets HEAD to itself, then removes the file (`store:302-309`), recreating case A. History never marks it HEAD, because it is claimed as a parent (`core/src/snapshot_history.cpp:35`, `47`).
* **Recommendation:** Use the parent recovered from a valid quarantined document, otherwise null. Forbid self-parent and cycles.

### B16. Treating "written, durability unknown" as an error aborts half-done operations
* **Lens:** INV (Blocker). IR, STR (Major).
* **Section:** Analysis item 3 (50).
* **Evidence (V/I, [S]):** `applyEnable` returns on any `remove` error before touching hardware (`rp:114-115`). If only the directory fsync failed after the rename (`atomic:51-58`), the entry is gone and the device stays disabled. `restore` likewise aborts at `svc:130-131` with the new state on disk.
* **Recommendation:** Three-valued result. Only "not written" aborts; the other continues and reports at the end. Write a rule per caller: `store:197`, `201`, `306`, `state:52`, `svc:156`. Opening the directory before the rename narrows the ambiguous case (ZO).

### B17. There is no safe wire value for "unreadable" or "too large"
* **Lens:** CMP (Blocker). DES, ZO, IR, STR, CBD (Major).
* **Section:** Open decision 3 (146); read classification (80).
* **Evidence (V, [S]):** Health is Ok, Corrupt, or Unsupported (`snapshot_models.hpp:42`). The client parser leaves any other string at Ok (`snapshot_json.cpp:30-32`, default `snapshot_models.hpp:61`), so a new value would show an unusable snapshot as healthy and offer Restore. `scanOneLocked` labels every failure except Unsupported as Corrupt (`store:277-285`), which is still "I/O error as corruption".
* **Recommendation:** Reuse `unsupported`, with the reason in the `read()` error and log. Add no health string under ApiVersion 4. Document the overload.

### B18. Completion item 5 contradicts a settled decision
* **Lens:** CBD (Blocker). DES, ZO, CMP, IR, STR, INV (Major).
* **Section:** Evidence of completion, item 5 (108).
* **Evidence (V, [S]):** Four tests require that an invalid `state.json` is moved aside and `load()` succeeds empty: `tests/unit/test_state_store.cpp:80-88`, `90-97`, `112-120`, `122-129`. The brief concedes only a possible oversized-snapshot change, and `test_snapshot_store.cpp` has no oversized test.
* **Recommendation:** Name the four as intentional inversions and reword item 5. Keep `MissingModprobeDirIsTolerated` (`test_snapshot_service.cpp:120-127`).

### B19. There is no safe way to learn that a restore is pending
* **Lens:** CBD (Blocker). DES, CMP, INV (Major). STR and IR object to the text-only carrier.
* **Section:** Settled decision (137); Analysis item 7 (58); outcome 2 (17).
* **Evidence (V/I, [S] for ordering):** The only probe is a mutation, which prompts polkit first (`rp:138-141`) and, if nothing is pending, really changes the system. Reads stay silent. CMP reports that GUI and TUI errors clear from the status line after 4 seconds.
* **Recommendation:** Log a startup warning naming both ids, the journal path, and both commands, and repeat it on each refusal. Decide whether an additive key in the `SnapshotList` JSON is allowed. Otherwise reword outcome 2 to "cannot mutate without being told".

### B20. A simpler design was not weighed: make `state.json` the commit point
* **Lens:** ZO (Blocker). Others did not raise it.
* **Section:** Central trade-off (66-70); Alternatives (110-122).
* **Evidence (V/I, [S] for current order):** The crash problem comes from dropping old entries (`svc:130`) before using them to re-enable (`svc:136`). ZO's order: capture, safety, modprobe write-back, re-enable, `replaceAll`, re-apply. A crash before `replaceAll` leaves the old state for the startup sweep; a crash after it leaves the new one.
* **Costs (ZO, SYN):** needs B10 first; changes the order in `snapshot-lifecycle` spec 28; can leave modprobe files half-written without a prompt; a rerun takes a new safety snapshot that no longer holds the original modprobe content, so the first one must survive retention (M1); only partly meets outcome 2.
* **Recommendation:** Compare it with the journal in the brief before choosing.

---

## Majors

### M1. A safety snapshot can be pruned two verbs after the restore
* **Lens:** DES, ZO, STR. **Section:** pruning; Goals (88). **Evidence (V by tracing, not run, [S]):** Pruning ranks the HEAD chain first, then off-chain files (`store:89-115`, `207-219`). With autos A1..A19, HEAD at A19 and live state X: restoring A19 writes safety X. The next verb's capture matches A19, so HEAD moves back (`store:185-202`). The verb after that writes Y: chain Y, A19..A1 is 20, so X is deleted while A1 survives. Pins that end with the journal do not help. **SYN addition (V/I):** an unreadable HEAD reads as "none" (`store:158-161`), so pruning falls back to wall-clock order (`store:209`); if the clock moved back, a new safety file can be deleted by its own `put()`.
* **Recommendation:** Retain the latest safety snapshot by rule. Skip pruning when HEAD cannot be read. Update the "at most 20" requirement.

### M2. A manual snapshot can silently be an automatic one
* **Lens:** DES, ZO, STR, CBD. **Section:** concept sentence. **Evidence (V, [S]):** `put()` ignores `trigger` on dedupe and reuse (`store:182`, `185-203`). `SnapshotCreate` can return an auto snapshot's id, drop the label, and leave it prunable (`store:212`). README 280-281 and `snapshot-store` spec 42 promise otherwise.
* **Recommendation:** Promote the metadata (the id hashes only the payload), or list as an explicit non-goal.

### M3. Directories, `exists()`, and enumeration are still "error treated as empty"
* **Lens:** all seven, in part. **Section:** Read classification (80). **Evidence (V, [S]):** An unreadable modprobe directory is captured as no files (`svc:68-69`), and restoring that snapshot **deletes** every `devmgr-*.conf` (`svc:144-147`). A failed `is_regular_file` has the same effect (`svc:70`). `exists(path, ec)` errors read as absent (`state:24`; `store:157`, `185`, `226`). An unreadable snapshot directory lists as empty with OK (`store:258`). Enumeration failure becomes "no devices" during restore, after the entries were dropped (`svc:167-168`, `188-189`), and in `applyDisable` it skips the cloned-serial downgrade (`rp:77-78`, `core/src/device_key.cpp:42-47`). Directory iteration can also throw on increment (I).
* **Recommendation:** Classify by `open` errno; only ENOENT is absent. Enumerate before mutation and refuse on error. Add evidence rows.

### M4. H is wider than Analysis item 6 says
* **Lens:** all seven. **Section:** Analysis item 6 (56); exceptions (86). **Evidence (V/I, [S]):** Entry strings such as `serial` come raw from sysfs (`probe:23-38`), and `save()` calls `dump(2)` (`state:52`), which throws after hardware changed (`rp:87-93`) and, today, after the entry entered memory. File *names* are JSON keys (`svc:76`). The hotplug thread has no catch (`platform/linux/src/udev_hotplug_monitor.cpp:72-75`, `155`), so a throw there terminates the daemon. A throwing startup sweep exits 1 (`main:128-130`) under `Restart=on-failure`. No one established that real hardware emits such a serial.
* **Recommendation:** Serialize the entry before the hardware call. Contain exceptions at the hotplug callback, sweep, and processor. Escape bytes in names placed in errors.

### M5. A real mid-read I/O error may take a different path from the probed permission error
* **Lens:** SYN only. **Section:** F, G, I; exceptions (86). **Evidence (V call path, I library behavior):** F, G, and I were probed with permission denied, which fails at open. With EIO or EISDIR the file opens and nlohmann reads the streambuf directly (`state:26`, `store:78`). On libstdc++ a streambuf read error throws `std::ios_base::failure`, which `allow_exceptions=false` does not cover; in `load()` that would reach the catch in `serve()` and exit 1. In capture, `content << in.rdbuf()` (`svc:75`) would swallow it and store truncated content as OK.
* **Recommendation:** Probe it. Build the read helper on `open`/`fstat`/`read`, require `S_ISREG`, and use `O_NONBLOCK` so a FIFO cannot hang the daemon.

### M6. Quarantine reports success when it fails
* **Lens:** DES, ZO, CBD (Major); STR inside a blocker; IR, CMP (Nit). **Section:** Honest `put()` (82). **Evidence (V, [S]):** `quarantineFile` ignores the rename error and returns the name (`atomic:71-72`); callers report "quarantined as X" (`store:121-126`). A rewrite would then overwrite the evidence.
* **Recommendation:** Return a `Result`. Never rewrite when quarantine failed.

### M7. Snapshots already poisoned by bug I remain valid
* **Lens:** IR, SYN. **Section:** not mentioned. **Evidence (V, [S]):** Snapshots captured with empty content or missing files have correct hashes (`svc:73-76`, `store:241`). Restoring one after upgrade still truncates or deletes live files (`svc:144-157`). Format v1 has no marker.
* **Recommendation:** A restore-time rule for replacing non-empty content with empty content or removing files, or a documented risk.

### M8. The new fail-closed rules can block every verb, including the way back
* **Lens:** DES, CBD, CMP, IR, STR (Major); INV (Nit). **Section:** size, UTF-8, read classification. **Evidence (V/I, [S]):** All device and module verbs capture first (`rp:141`, `151`, `185`, `200`, `217`), and so does restore (`svc:118`). One unreadable, non-UTF-8, or oversized `devmgr-*.conf` blocks Enable and Restore. Installs that work on 0.6 can stop mutating after upgrade. `state.json` has no size limit today (`state:25-26`, `49-53`); a read cap without a save cap recreates C there. A newer-format snapshot over 1 MiB is quarantined before its version is read (`store:76`, `228-233`).
* **Recommendation:** Name the file, reason, and repair. Set limits per file type and check them before the hardware call. Decide explicitly whether Enable may be refused.

### M9. `state.json` version and earlier quarantines are not covered
* **Lens:** DES, STR, IR, INV, CBD. **Section:** Strict version check (84); item 1 (46). **Evidence (V, [S]):** `load()` never reads `version` (`state:26-45`). Installs where 0.6 already quarantined `state.json` upgrade with the file absent and a `.bad-*` sibling, which reads as a first run. A 0.6 daemon will quarantine the invalid file the new one deliberately keeps.
* **Recommendation:** Strict version rule for `state.json`. Decide whether absent plus `.bad-*` is degraded or a warning. Document "repair before downgrade".

### M10. Degraded mode never ends by itself
* **Lens:** CMP, DES, INV, IR. **Section:** Degraded mode (81). **Evidence (V, [S]):** `load()` runs once (`main:106-107`) and its error only reaches the log.
* **Recommendation:** Retry under the mutex when a verb is refused, then run the deferred sweep, or put the restart command in the error text.

### M11. Open decision 2's reason is false
* **Lens:** DES, CBD, CMP, IR, INV. **Section:** Decision 2 (145). **Evidence (V, [S]):** Enforcement and convergence write `guardSuspended` and `lastSysfsPath` (`enf:78`, `92`, `96`; `svc:237`, `257-258`), and both are in the hashed payload (`daemon/src/entry_json.cpp:16-18`). A third version of `state.json` exists.
* **Recommendation:** Define "old or new" by entry keys. Decide pausing separately (Conflict 5).

### M12. The modes are a state machine spread over several classes, with no verb list
* **Lens:** STR, CMP, IR, DES (as a required table). ZO dissents on needing a mode. **Section:** Degraded (81); Resume (90). **Evidence (V, [S]):** `StateStore::entries()`, `listDisabledDevices()`, and `capturePayload()` cannot express "unknown". `SnapshotDelete` takes no snapshot (`rp:270-276`). The brief does not say which verbs "other mutating verbs" covers.
* **Recommendation:** A table of every verb plus sweep and hotplug, by state (normal, invalid, unreadable, restore pending, disable pending, journal bad, combinations). `Result`-typed accessors.

### M13. The error code and text for the new refusals are not chosen
* **Lens:** CMP, DES, IR, STR, CBD; INV inside C9. **Section:** 137. **Evidence (V, [S]):** Conflict is sent as `CriticalDevice` (`dbus_contract.hpp:37-38`), Busy collapses to Io (47-48), and Unsupported already means "too old" or "newer format". The CLI scans Io text for markers such as "is masked" and may return exit 4 instead of 5 (`cli/src/cli.cpp:34-60`). `policy:140-141` forbids matching on message text, so nothing can detect the state programmatically. `snapshotBefore` wraps the cause (`rp:42-45`).
* **Recommendation:** Io, exit 5, text tested against every marker, with both short ids and both commands. Declare the text unparseable.

### M14. A lost reply is indistinguishable from "not run"
* **Lens:** CMP, STR, CBD (Major); INV (Nit). **Section:** Resume (90). **Evidence (V/I, [S]):** The client times out after 2 minutes (`dbus_privileged_channel.cpp:231`), and NoReply becomes "helper timed out", exit 4 (`dbus_contract.hpp:66-68`). If the daemon finished, a retry is a *new* restore, and the original safety id never reaches the user.
* **Recommendation:** Retain the last completed pair, or at least log it. Document "outcome unknown".

### M15. Where the refusal check runs matters
* **Lens:** CMP, INV, DES, IR; STR (Nit). **Section:** Resume (90). **Evidence (V, [S]):** Verbs authorize before locking (`rp:138-141`), so a check beside the snapshot prompts for a password and then refuses. The IPC fixture waits for NotFound on a bogus path (`tests/ipc/test_ipc_round_trip.cpp:105-112`), so a check before path validation stops pending and degraded IPC tests from starting.
* **Recommendation:** After argument and path validation, before guard and polkit, and again under the mutex.

### M16. `ListDisabledDevices` failing needs a compatibility ruling
* **Lens:** DES, STR, IR, CBD, CMP, ZO. **Section:** Degraded (81); non-goal (98). **Evidence (V, [S]):** The method cannot fail today (`rp:221-223`, `adaptor:67-85`), and `policy:96` forbids changing the observable semantics of an existing verb.
* **Recommendation:** Keep the error and write the ruling into the policy. Add a client compatibility test.

### M17. L, F, G, and I are more reachable than the brief says
* **Lens:** CBD, CMP, IR (L); ZO, CBD, IR, STR, INV, CMP (permissions). **Section:** Strongest argument (72-74); item 10 (64). **Evidence (V/I, [S]):** No signal handler exists in `daemon/`, and the deb `prerm` stops the daemon on upgrade under systemd (`packaging/deb/prerm:6-9`), so an upgrade during a restore can cause L. The RPM leaves the old daemon running on upgrade (`packaging/rpm/preun:7-11`), and ApiVersion 4 cannot reveal that. The unit keeps only `CAP_SYS_MODULE` (`daemon/data/devmgrd.service:75`), so production root lacks `CAP_DAC_OVERRIDE` and obeys file modes: a wrong owner or mode is enough for F, G, or I. OpenRC has no such bound.
* **Recommendation:** Correct the brief's text. Decide whether SIGTERM waits for the current verb. State that an upgrade *from* 0.6 mid-restore leaves no journal.

### M18. Path-only matching can act on a different device
* **Lens:** CBD, SYN. **Section:** Resume; disable intent. **Evidence (V/I, [S]):** Matching accepts key **or** stored path (`svc:44-46`, `193-195`; `enf:34-37`; `state:109-111`), and `find_if` returns the first hit, so a path match on the wrong device can beat a key match on the right one. Re-enable passes the old `lastDriver` as `driver_override` (`svc:179`, `ctl:74-77`). **SYN addition (V):** udev keys use `ID_SERIAL_SHORT` then `ID_SERIAL` (`udev_device_mapper.cpp:54-57`), while the sysfs probe uses the `serial` attribute (`probe:38`), so keys from the two sources can fail to match.
* **Recommendation:** Resume and intent completion require a key match, compared within one source.

### M19. HEAD needs its own rules
* **Lens:** IR, CBD; DES (Nit). **Section:** Read classification (80). **Evidence (V, [S]):** An empty HEAD is legal (`store:305-306`). Deletion can point HEAD at a pruned parent (`store:302-307`), so case A needs no external damage. A quarantined HEAD would list as a corrupt snapshot (`store:262-266`).
* **Recommendation:** Define empty, dangling, garbage, unreadable. Never quarantine HEAD.

### M20. Deduplication upgrades "durability unknown" to success
* **Lens:** DES. **Section:** Honest `put()` (82); item 3 (50). **Evidence (V/I, [S]):** After a failed directory fsync, the next `put` finds the file and skips the write without fsync (`store:185-199`). Verifying content does not prove durability.
* **Recommendation:** On reuse, fsync file and directory before the id can be journaled.

### M21. A kill between the `driver_override` write and its clear leaves it set
* **Lens:** CBD, IR, SYN; INV (Nit). **Section:** D2, L. **Evidence (V/I, [S]):** `ctl:76-84`. A retry without the hint does not clear it (`ctl:75`).
* **Recommendation:** Accept explicitly, or clear it during recovery.

### M22. Convergence discards failed saves and reports "ok"
* **Lens:** CBD, SYN. **Section:** concept sentence. **Evidence (V, [S]):** `svc:256-259`.
* **Recommendation:** Report them as item detail and decide whether they affect completion.

### M23. Unprivileged reads change the store
* **Lens:** CBD; STR, IR, DES inside blockers. **Section:** pinning (88). **Evidence (V, [S]):** `SnapshotList` and `SnapshotDiff` need no authorization and can quarantine (`rp:225-244`, `store:274-275`).
* **Recommendation:** Decide whether pinned ids may be quarantined by a read, and log every quarantine.

### M24. The daemon has no operational log for the code being changed
* **Lens:** CBD. **Section:** "say why" (62). **Evidence (V):** `spdlog` appears only in `enforcement_service.cpp` and `main.cpp`. Open, write, and fsync errors omit errno (`atomic:18-44`, [S]).
* **Recommendation:** Log startup state, restore phases, journal write/remove/resume, quarantine, prune, and failed saves. Errors carry operation, path, and errno.

### M25. Analysis item 8 describes systemd after a reboot only
* **Lens:** CBD, STR, CMP, DES, IR. **Section:** item 8 (60). **Evidence (V, [S]):** After a crash, `Restart=on-failure` restarts and sweeps at once. OpenRC starts the daemon directly, unsupervised (`packaging/devmgrd.initd`).
* **Recommendation:** Describe both.

### M26. Scan cost against the 5-second list timeout
* **Lens:** DES. **Section:** Honest `put()` (82). **Evidence (V code, I numbers):** `list` and every new `put` parse and hash all snapshots (`store:203`, `254-286`). Manual and `.bad-*` files are unbounded.
* **Recommendation:** State a supported maximum. Do not parse `.bad-*` bodies when pruning.

### M27. The spec and document list is too short
* **Lens:** all seven, in part. **Section:** Spec updates (91). **Evidence (V):** Also affected: `snapshot-ipc` 36, `backend-availability`, `snapshot-store` 42 and 52-57, `snapshot-lifecycle` 28, `policy:156` and `167-170`, `docs/PRIVILEGE-AUDIT.md:47` (journal missing; HEAD listed in the wrong directory) and `:46` (claims a write-back ownership gate that exists only on capture, `svc:72`), README 270-290, `state_store.hpp:12-16`, `snapshot_service.hpp:43-48`.
* **Recommendation:** Add them. Apply `isDevmgrOwned` at write-back too.

### M28. The test plan misses required branches and overstates limits
* **Lens:** all seven. **Section:** Evidence of completion (104-108). **Evidence (V/I, [S]):** A directory at `<file>.tmp` reaches only the open failure (`atomic:38-39`). `FakePal` is `final` with no exit hook (`tests/fakes/fake_pal.hpp:11`). Constructing crash states on disk covers kill points a fake cannot reach. E probably is reproducible. Details in answer 7.
* **Recommendation:** Adopt the techniques in answer 7 after a short probe of the inferred ones.

---

## Nits

Lens, section, and status in parentheses.

* **N1.** Compare signed and unsigned versions separately; a large unsigned read as `int64` becomes negative, so "below 1 is invalid" would quarantine a future version (`store:231`). (ZO, IR; 84; V/I)
* **N2.** Kills can leave `*.tmp` files, including in `/etc/modprobe.d`; capture ignores them (`svc:31-33`). Assert it in a test. (IR, CBD; 106; V/I)
* **N3.** `create_directories` errors are ignored and the new directory's parent is not fsynced (`atomic:33-34`). (STR, CBD; 50; V/I)
* **N4.** `test/vm/upgrade-matrix.sh` scenario 1 looks self-contradictory: it snapshots (139), creates the modprobe file (144), restores (151), and expects the file to survive (152), but `svc:144-147` would delete it. Fix before relying on it. (IR; V by reading, [S])
* **N5.** "Journal" and "degraded" already mean other things in this project. Consider other names. (CMP; 81, 87; V)
* **N6.** `hardening-fuzz-recovery` names a non-goal. (CMP, STR; 5; V)
* **N7.** Rewritten or unreadable rows would show 1970 and trigger auto (`store:282-285`). (CMP; V)
* **N8.** Replace the seeded property tests with table tests. (ZO; 107; judgment)
* **N9.** `jsonSize` (`request_validation.hpp:100`) has no caller, and its `InvalidArgs` code is wrong for a store failure. Reuse the constant. (ZO; 83; V, [S])
* **N10.** Added fsyncs are acceptable for a user-driven verb: about nine instead of six. (DES; V count, I latency)
* **N11.** The bus name is requested before state loads (`main:97-106`), so unit status says nothing about degraded or pending. (CBD; 60; V/I)

---

## Direct answers to the 8 points

Synthesizer's answers.

### 1. Can any path remove or invalidate `source_id` or `safety_id` while a restore is pending?

**Yes.**

| Path | Effect | Evidence |
| --- | --- | --- |
| Pruning | The restore's own `put()` can delete the **source** before the journal exists (J). While pending, pruning runs only through another `put()`, for example B4's extra snapshot, so pins must cover that too. Right after completion it can delete the **safety** id (M1) | `store:203`; `89-115` (V) |
| `SnapshotDelete` | Deletes either, unless explicitly refused. Pinning must cover it | `rp:270-276`, `store:295-312` (V) |
| Quarantine | Any read, including unprivileged list and diff, can rename either away. After slice 1 only real corruption should trigger it, but pins do not prevent it | `store:222-247`, `274-275` (V) |
| Dedupe onto HEAD | `put()` returns HEAD's id without opening the file, so `safety_id` can name a missing or corrupt file (A) | `store:182` (V) |
| Reuse of an existing file | Same, plus no fsync (M20). The safety id can be an older manual or auto snapshot with its old metadata | `store:185-199` (V); dedupe onto a manual one shown at `tests/ipc/test_ipc_round_trip.cpp:304-306` |
| `.bad-*` sibling | Does not remove the file but can hide it in listings or make the CLI refuse its id | `store:93`, `109-110`; B14 (V) |
| HEAD movement | Deletes nothing. It reorders pruning (M1) and can leave HEAD dangling (M19) | `store:200-202`, `302-307` (V) |
| 0.6 daemon after downgrade | Can prune, delete, and quarantine both, and change state. **Cannot be prevented**, only detected on return (B4) | V for 0.6-equivalent code |
| Equal ids | If live state equals the source, both ids are the same. The journal must allow it | follows from `store:182`, `svc:118-122` (V/I) |

Required: an explicit protected-id set given to prune, delete, and quarantine; verification and fsync of both files before the journal is written; stale detection for downgrades.

### 2. Are the two ids sufficient after a kill at any point? What about a different id?

**Sufficient for file contents, entries, and the re-enable list**, if B8's algorithm, B4's drift check, B6's completion rule, and M20's fsync are added. **Not sufficient for** per-item results, edits made after the crash, a sticky `driver_override`, or a restore that began degraded.

| Kill point | State on disk | Resume |
| --- | --- | --- |
| During safety `put()` | Possibly an orphan snapshot or moved HEAD | Nothing pending. Source may already be pruned (J) |
| After `put()`, before journal | Old state | Nothing pending |
| After journal, before `replaceAll` | Old state | Full restore |
| Between `replaceAll` and the end of modprobe write-back | New entries, mixed files | Correct only with `pre` = safety |
| Before or during re-enable | New entries, devices disabled with **no entry** | Correct only with `pre` = safety. Without resume, outcome 1 |
| Inside `enableViaProbe` | `driver_override` may remain set | Repaired only if the same hinted re-enable is repeated |
| During re-apply | Entries plus changed `guardSuspended` or `lastSysfsPath` | Correct, but not by hash comparison |
| After convergence, before unlink | Done | Harmless repeat if kernel writes are idempotent |
| After unlink, before directory fsync | Journal may return after power loss (I) | Stale journal (B4) |
| After completion, before reply | No journal | A retry is a new restore (M14) |

**Hardware repeats:** repeated `authorized` and `drivers_probe` writes look harmless, but no one verified the kernel behavior.

**Unplugged or replugged:** `authorized` and the driver binding belong to the live device, so a replugged device comes back with default state (I). A device absent at resume and not in the target can therefore be treated as complete. Exceptions: enumeration failure looks like absence (M3), and a different device at the stored path can be matched (M18). A replugged device that *is* in the target is handled by hotplug enforcement.

**Different id while pending:** undefined. The brief's refusal rule suggests rejection, but does not say it. Allowing it without new rules would capture a mixed state as the new safety net and overwrite the journal. Recommended: only `source_id` (resume) and `safety_id` (rollback). Anything else is refused.

### 3. Where does the journal's own lifecycle fail?

* **Torn:** tmp, fsync, rename prevents a torn file from a process kill. Damage or a newer version remains possible and has no rule (B5).
* **Unreadable or invalid:** the ids are unknown, so the only exit (same id) is impossible. Absent-equivalence breaks the contract. Blocking needs a documented manual exit. Logging both ids at creation gives a second copy.
* **Cannot be written:** refuse before mutating. With pinning in `put()`, nothing has been lost yet.
* **Cannot be removed after completion:** undefined. Return an error and keep it pending; a resume repeats the work. The error must say the restore itself finished.
* **Removed but not fsynced:** can return after power loss and later undo newer changes (B4).
* **With an *invalid* `state.json`:** resume is the one restore that can be sound while degraded, because `pre` comes from the safety payload. Preserve the invalid file by copy or link first. DES also suggests allowing it.
* **With an *unreadable* `state.json`:** both conditions refuse, so nothing can proceed until root intervenes and the daemon reloads (M10). Document it.
* **Single slot:** an unresolved disable intent would be overwritten by the next operation.
* **Startup order:** load state, read journal, reconcile intent, sweep, start hotplug (`main:106-119`).
* **Downgrade:** 0.6 leaves the file and changes state around it.

### 4. Degraded mode: which paths read or write `StateStore`, and is there a way out?

**Readers that see "empty":** `capturePayload` (`svc:67`: create, pre-verb snapshot, restore, live diff), `reApplyRestored` (`svc:190`), `applyEnable` (`rp:109`), `listDisabledDevices` (`rp:222`), `sweep` (`enf:33`), hotplug `findFor` (`enf:54`).

**Writers:** `upsert` (`rp:93`), `remove` (`rp:114`), and `replaceAll` (`svc:130`) always reach `save()` and would overwrite the kept file. `setGuardSuspended` and `setLastSysfsPath` (`enf:78`, `92`, `96`; `svc:237`, `257-258`) return NotFound on an empty list and do not save (`state:79-100`). All five should still refuse inside `StateStore`, so that no caller has to remember.

**Easy to miss:**
* `SnapshotDiff(id, "")` would show every recorded disable as enabled. It must fail.
* `SnapshotDelete` does not go through `snapshotBefore`, so it keeps working and could delete the only good snapshot.
* Sweep and hotplug become silent no-ops. Nothing tells the user enforcement stopped.
* `exists()` errors (`state:24`), a future `version`, and an absent file with a `.bad-*` sibling all still read as empty (M3, M9).
* Client side, the overlay is missing, so unbind-disabled devices look enabled (B13).

**Way out:** none through the API as designed, apart from open decision 1, which is unsafe (B7). *Unreadable:* fix the cause and restart, or retry `load()` (M10). *Invalid:* a manual repair procedure, which must say that deleting the file discards every recorded disable. Enable is refused too, so a user cannot re-enable a device through devmgr until then.

### 5. Does comparing the disable journal with hardware give a correct answer?

**`authorized`:** only for USB, and only if the prior value was recorded. The controller uses the attribute on any bus (`ctl:113-114`), but both probes report Disabled only for USB (`probe:39-41`, `udev_device_mapper.cpp:90-91`). On another bus the intent would be dropped while the device stays disabled. An unreadable attribute reads as Active. `lastDriver` is legitimately empty.

**Driver unbind:** no. "No driver" can mean devmgrd unbound it, it never had one, another tool unbound it, or its module is not loaded. Completing the record claims a disable nobody may have asked for, and enforcement then maintains it. **`lastDriver` is unrecoverable** after the unbind; a later enable probes without `driver_override` and may bind another driver.

**Both:** "absent" and "cannot tell" are undefined, the path may hold another device, and udev and sysfs keys can differ (M18). A reboot resets the hardware, so the intent should then be dropped; INV proposes recording the boot id.

**Fix if kept:** record key, path, mechanism, prior driver, prior enabled state, and boot id before the write, and use three results. **Argument for not keeping it:** Enable works without an entry (`rp:108-119`) and reboot resets sysfs, so what is lost is the driver hint and the explanation.

### 6. Does anything break the frozen D-Bus contract or the semantics rule?

* **Clear violation if chosen:** using Conflict (`CriticalDevice`) for pending or degraded (`policy:98`). Unsupported is also already used for other failure classes. Use Io.
* **Needs a written ruling:** `ListDisabledDevices` failing (M16). Signatures and names do not change, but `policy:96` covers semantics. SYN's view: an error is better than a false empty list, but the policy has no such exception today.
* **Needs a written ruling:** refusing `SnapshotRestore` of other ids, `SnapshotCreate`, and `SnapshotDelete` while pending. They already can fail with Io. The documented undo scenario must keep working, so `safety_id` must be accepted (B2).
* **Changes meaning:** a resumed restore returns the *original* safety id, not one captured by this call. `lifecycle` spec 42-47 should say so.
* **Breaks old clients without touching a signature:** a new health string (B17), and the GUI/TUI verb gating (B13).
* **Undecided:** an additive key in the `SnapshotList` JSON. The policy lists verbs, properties, and error names only.
* **On disk:** format v1 is unchanged. "Corrupt" semantics change for oversized and unreadable snapshots, and dedupe and prune requirements must be modified (M27).

### 7. Can each failure be tested deterministically, without hooks, including as root?

**Probably yes for almost all.** Nothing below was run. Techniques marked (I) need a short probe first.

| Case | Technique | Root-safe |
| --- | --- | --- |
| A | Remove or tamper with the HEAD file, `put()` again, then list **and** restore by full id, delete, and check the parent | Yes |
| B | Table of versions, signed and unsigned | Yes |
| C | Payload just under and over the limit of the written form | Yes |
| D, K | Directory at `state.json.tmp` | Yes |
| D2 | Same, for the live failure; new controller fake for the kill | Yes |
| E | Forked child with no free descriptor calling `read(id)`, not `list()`: `exists` and `file_size` need no descriptor, the open fails, and the file is quarantined (`store:69-79`, `225-230`) (I). The brief's probe left one descriptor free and used `list()` | Yes |
| F, G | Directory in place of the file (EISDIR), symlink loop (ELOOP, stat-level), symlink to `/proc/self/mem` (EIO mid-read) (I) | Yes |
| F, G, I by permission | Forked child that drops `CAP_DAC_OVERRIDE` and `CAP_DAC_READ_SEARCH` with `capset`, matching the production unit (I). Changing uid also works but needs readable temp directories | Yes |
| H | Bad content, bad file name, and bad serial | Yes |
| I | File **and** directory variants. ELOOP does not reach the file variant, because `is_regular_file` skips it (`svc:70`) | Yes, as above |
| J | Restore the oldest of 20 | Yes |
| L | Construct each crash-prefix state on disk and start fresh stores; keep one real fork-and-kill test | Yes |
| Disk full | `<file>.tmp` as a symlink to `/dev/full`, or `RLIMIT_FSIZE` with SIGXFSZ ignored (I) | Yes |
| Post-rename fsync failure | Directory mode 0300: rename works, `open(O_RDONLY)` at `atomic:58` fails, with capabilities dropped (I) | In the child |
| B10 | Fake prober that removes the entry inside `probe()` | Yes |

* The unit image has no `USER`, so its tests run as root (`Dockerfile:41`), and one permission test already skips (`tests/unit/test_sysfs_device_controller.cpp:75`).
* Fakes reach `ISnapshotStore`, enumerator, controller, and prober. They cannot reach journal to `replaceAll`, `replaceAll` to the first modprobe write, between modprobe files, or the unlink. On-disk construction covers those without a seam, so the exception in 106 is mostly unnecessary.
* Not testable here: fsync ordering under power loss, and real kernel idempotency. Say so.
* "Fails on today's code" cannot literally apply to tests of new journal types. For D2 and L, first write a test through existing interfaces that shows the bad state today.

### 8. Is the two-slice split sound, and what can be cut?

**The direction is sound. The contents are not.**

**Slice 1 must add:** disable rollback (B1), enforcement re-check (B10), J's pin (B3), one row per id and the parent rule (B14, B15), three-valued writes (B16), existing health values (B17), directory, `exists`, and enumeration errors (M3), serialization before hardware and the hotplug catch (M4), `Result` from quarantine (M6), and the client change or its documented absence (B13). It can still avoid a new on-disk file.

That is large. A possible sub-split: 1a local fixes without a mode (A, B, C, D with rollback, F, H, I, J, K, B10), then 1b degraded mode with its client changes (G).

**Slice 2 is not ready to design** until B2, B4, B5, B6 are decided and B20 is compared.

**Can be cut:** open decision 1's allow option; the disable journal, if B1 and an explicit spec exception ship; seeded property tests; possibly the restore journal, if B20 wins.

**Cannot be cut without narrowing the headline sentence:** B10, B11, and M2.

---

## Conflicts between reviewers

1. **Disable journal.** ZO: cut it. DES, STR, IR, CBD, CMP, INV: their recommendations assume it exists and make it complete. The facts match; the value judgment does not.
2. **Restore journal.** ZO: compare commit-last first (B20). The other six repair the journal and did not consider commit-last.
3. **Is degraded a mode?** STR: one gate object. ZO: no flag; `StateStore` keeps its load error and `capturePayload` returns a `Result`, so refusal follows from `snapshotBefore`. ZO itself notes that `SnapshotDelete` still works under its version.
4. **Enable ordering.** INV: journal it, or reverse the order. STR and DES: journal, or remove the entry only after hardware confirms. IR, CBD, CMP: journal, or state the exception. ZO: narrow the sentence, because the pre-enable snapshot covers it. STR disagrees that it covers it, because restoring it re-applies the disable. SYN: both are right. It restores the record and then the user must enable again.
5. **Enforcement while pending.** DES: pause it (or define a comparison that ignores the two fields). CMP: pause its writes or the whole sweep. CBD: gate it explicitly. STR and INV: make it one critical section, without asking for a pause.
6. **Failed hardware re-enable and completion.** DES: completes only if a record remains. CMP: partial convergence is completion. INV: clear the journal but keep the safety pin until the next successful restore. ZO: complete means all steps attempted. STR and IR: undecided, the author must choose.
7. **B13.** ZO says the app already handles the error (`facade:45-54`). CMP and IR traced that handling to disabled verbs. SYN read both ends and confirms CMP and IR.
8. **Additive `SnapshotList` key.** INV proposes it. CBD asks for a decision. CMP and DES offer logging, or rewording outcome 2. ZO relies on `SnapshotDiff(id, "")` to show unfinished work, which CMP's B9 shows can read as identical when only hardware is unconverged.
9. **Safety id on resume.** The brief: never replace. DES, ZO, CMP, IR, CBD: keep it, but take an additional snapshot or refuse on drift. ZO words its option as "a new safety snapshot".
10. **Orders of severity.** Hotplug race: Blocker for DES, STR, INV, CBD; Major for ZO, IR. Self-parent: Blocker for CBD; Major for DES, ZO, IR, STR. Test-suite claim: Blocker for CBD; Major elsewhere. Restore while degraded: Blocker for five; Major for ZO, INV.
11. **J's impact.** CBD: the restore still completes from memory, so only the snapshot file is lost. Others treat losing it as a safety-net failure.
12. **Unprivileged disclosure.** CMP argues an early pending check reveals nothing new, because `SnapshotList` already shows ids. No one disputed or examined whether *pending* itself is sensitive.

---

## Strongest case against the change

1. **The journal is a second state machine inside a privileged daemon.** It needs a format, version, location that 0.6 cannot misread, read classes, durable removal, drift detection, a pin protocol, a completion rule, an abort path, a manual procedure, and a downgrade matrix. All of those were found missing in the proposal before any code exists. Each is a new way to fail.
2. **It can create the harm it prevents.** The blocked states remove the user's ability to re-enable a device. Today one bad file degrades quietly, which is wrong, but the user can still act. Afterward one bad `devmgr-*.conf`, an unreadable `state.json`, or a corrupt source can block Enable until root intervenes (B2, M8, M10), and the GUI may say only that the service is unavailable (B13).
3. **It does not reach its own sentence.** Enable, failed re-enable, the hotplug race, and manual-onto-auto dedupe break it without any fault injection or outside the journal's scope (B10, B11, M2).
4. **Much of D2's harm is already recoverable.** Enable works without an entry, and runtime sysfs state resets on reboot (I). What a disable journal saves is a driver hint.
5. **The justification for the journal is the weakest evidence.** D2 and L, the cases that need it, are "Read" only. No incident is known, and no one measured how long a restore takes, so the size of the kill window is unknown.
6. **A cheaper path covers most real exposure.** Honest reads and writes, disable rollback, the hotplug re-check, and J's pin need no new file. The order change in B20 may cover most of L.

**What this argument leaves out:** the store fixes are not in doubt. F, G, and I are reachable on shipped systemd installs by an ordinary ownership mistake (M17), and I destroys real configuration. The case against applies to slice 2 and to the degraded mode's client impact, not to the local fixes. Postponing the journal leaves outcome 2, and the crash part of outcome 1, unmet, as the brief says at line 74. An upgrade during a restore can cause L (M17), so that gap is not purely theoretical.
