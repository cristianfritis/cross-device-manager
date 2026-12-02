## Why

`devmgrd`'s rule is that no change happens without a way back, and probes run on 2026-12-01 against the current tree show that rule breaking in ordinary conditions. `put()` returns the id of a snapshot whose file is missing or corrupt. A valid file that cannot be opened is quarantined as corrupt. An unreadable `devmgr-*.conf` is captured as empty, so restoring that snapshot empties the real file. Restoring the oldest of 20 automatic snapshots deletes the snapshot being restored. A failed save leaves memory changed, and a device can stay disabled with no record. The shipped systemd unit drops `CAP_DAC_OVERRIDE`, so a wrong owner or mode on one file is enough to reach most of these. This must be fixed before a stable release.

This change is slice 1a of the devmgrd recovery contract. The full design, the evidence for every finding ID (A–K, B1, B10, …), and the author's decisions Q1–Q5 are in `docs/designs/devmgrd-store-integrity.md`; its predecessor is `concepts_brief.md`.

## What Changes

- Every store read is classified as absent, bytes, too large, or failed. Only bytes that were read in full and then failed validation may be quarantined. A file that cannot be read is reported and left untouched, and listed with the existing `unsupported` health.
- Snapshot creation returns an id only for a file that exists, parses, matches its hash, and has been flushed to disk. Repair keeps one listing row per id, and a snapshot never becomes its own parent.
- The 1 MiB limit applies to writing and reading, for snapshots and for `state.json`. `formatVersion` is compared without narrowing.
- `state.json` changes are written first and applied to memory after. A write that cannot be confirmed durable is reported as `Io`, never as success.
- A disable whose record cannot be saved re-enables the device. An enable removes the record only after the hardware change succeeds; if that removal cannot be saved, the device stays enabled and the error says enforcement will disable it again.
- Hotplug enforcement re-reads its record under the apply lock before acting.
- The restore source is protected from pruning. A manual snapshot never becomes a prunable automatic one.
- Non-UTF-8 content or names in `devmgr-*.conf`, and device strings that cannot be stored, are refused with an error that names them with the bad bytes escaped. No exception crosses a store or thread boundary.
- **BREAKING (behavior, not interface):** an unreadable or invalid `state.json` now stops `devmgrd` at startup, with the file left in place and the path named in the log. Today the file is quarantined and the daemon starts with no recorded disables. Slice 1b will replace the exit with a degraded mode.
- **BREAKING (tests):** four `test_state_store.cpp` tests that assert move-aside-and-start-empty are inverted on purpose.
- Not changed: D-Bus verbs, signatures, error names, health values, and ApiVersion 4; snapshot format v1 and `state.json` v1; packaging and the privilege audit.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `snapshot-store`: deduplication only against a verified file; manual promotion; protected ids in pruning; one listing row per id and the parent rule; only fully read bytes may be quarantined; `unsupported` covers unreadable and oversized files; equal size limit on write and read; strict version comparison; HEAD is never quarantined.
- `snapshot-lifecycle`: a capture error refuses the mutating verb; the disable rollback and the enable ordering; the restore source survives its restore; an unconfirmed `state.json` write during a restore still converges and then reports `Io`.
- `snapshot-ipc`: the error taxonomy gains two cases: an unreadable or oversized snapshot is `Io` with the file left untouched, and a restore whose `state.json` write is not confirmed durable is `Io` naming the safety snapshot after convergence finishes.
- `daemon-hardening`: store I/O results are classified; no exception crosses a store or thread boundary; an unloadable `state.json` stops the daemon; error text names the operation, the file, and the system error with invalid bytes escaped.

## Impact

- **Code:** `daemon/` only, in `atomic_file`, `snapshot_store`, `state_store`, `snapshot_service`, `request_processor`, `enforcement_service`, and `main.cpp`. The interface changes are internal to the daemon: `ISnapshotStore::put` gains protected ids, and the `StateStore` mutators return a three-valued write outcome.
- **Tests:** a new `test_atomic_file.cpp` and a header-only `tests/support/without_dac.hpp`; additions to the snapshot store, state store, snapshot service, request processor, enforcement, IPC, and CLI tests; small hooks in `FakePal` and `FakeCriticalityProber`.
- **Docs:** `docs/COMPATIBILITY-POLICY.md` §2, plus restore-limit and troubleshooting entries in `README.md`, `BETA-TESTING.md`, and `docs/RELEASE-NOTES-TEMPLATE.md`.
- **Dependencies:** none added.
- **Systems:** for upgraded installs, a `state.json` that 0.6 would have quarantined now prevents the daemon from starting. Downgrading to 0.6 reads every file this version writes.
