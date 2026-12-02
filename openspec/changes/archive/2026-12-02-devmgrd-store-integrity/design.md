## Context

The full design is `docs/designs/devmgrd-store-integrity.md`. Every section of it was approved by the author on 2026-12-01 and reconciled with `concepts_brief.md`. This file records the decisions an implementer needs and links to that document for evidence, CUJs, and the file-by-file plan. Finding IDs (A–K, B1, M2, …) refer to the brief and to `goldfish_brainstorm_report.md`.

Current state, verified by probes on 2026-12-01: `JsonSnapshotStore::put` trusts `HEAD` without opening the file it names. Reads use `ifstream` and `fs::exists` with discarded error codes, so a read error looks like corruption or absence. `StateStore` mutates memory before saving. `applyDisable` changes hardware before recording it, and `applyEnable` deletes the record before touching hardware. Enforcement copies an entry before taking the apply mutex. Pruning inside `put()` can delete the snapshot a restore is reading.

Constraints: D-Bus ApiVersion 4 and its error names and health strings are frozen; snapshot format v1 and `state.json` v1 are frozen; no new dependency; no production test hooks; tests must run as non-root on the host and as root in the CI container.

## Goals / Non-Goals

**Goals:** the eleven rules in the design doc's Goals section. In short: a returned snapshot id is restorable; only content can be called corrupt; memory follows disk; a device is never left disabled without a record; the restore source survives; manual snapshots stay manual; no exception crosses a store or thread boundary; every refusal names what failed.

**Non-Goals:** degraded mode and its GUI/TUI change (slice 1b); crash-safe restore order and idempotent rerun (slice 2); any journal or new state file; D-Bus or format changes; fuzzing; defense against root; undoing module or bind/unbind verbs.

## Decisions

**D1. One file-access layer with explicit results.** `atomic_file` gains `readFileBounded`, `listDirectory`, a three-valued `WriteOutcome` from `atomicWriteFile`, a `quarantineFile` that reports failure, `isValidUtf8`, and `escapeForMessage`. Reads use `open`/`fstat`/`read` with `O_NONBLOCK` and require a regular file. *Why:* the stream path turns `EIO` into an exception or a silent short read, and `fs::exists(…, ec)` hides errors. *Alternative:* keep `ifstream` and check stream state — rejected because libstdc++ does not report the errno, and a FIFO would still block.

**D2. Snapshot creation verifies before it returns an id.** Dedupe and reuse read and verify the existing file, then `fsync` it and its directory. Missing → write; corrupt → quarantine (must succeed) → write; unreadable or oversized → `Io`, untouched. The parent rule forbids self-parenting. *Alternative:* trust `HEAD` (today) — rejected by A.

**D3. Unusable-but-present snapshots reuse `unsupported`.** *Why:* existing clients read any unknown health string as healthy and would offer Restore (B17). *Alternative:* a new health value — rejected; it needs an ApiVersion bump.

**D4. Protected ids are a parameter of `ISnapshotStore::put`.** *Alternative:* a separate `prune()` call after each operation — rejected while drafting and confirmed by the author: callers would have to remember to prune, and to do it in the right order.

**D5. `StateStore` writes a copy, then adopts it.** Mutators return `WriteOutcome`, because callers must tell "not written" (memory unchanged; B1 rollback allowed) from "written but not confirmed durable" (memory equals disk; no rollback). **An unconfirmed write is never reported as success** (author, during reconciliation): verbs return `Io` saying the change was applied. *Alternative:* success with a warning — rejected (design doc, Alternative M).

**D6. Disable rolls back; enable leaves the device enabled (Q2).** A disable whose record is not written re-enables the device. An enable runs the hardware change first; if the record removal is not written, the device stays enabled and the error says enforcement will disable it again. *Alternative:* re-disable at once — rejected because on a full or read-only `/var` it would block re-enabling a device the user may need.

**D7. An unloadable `state.json` stops the daemon (Q1).** `load()` never quarantines. `main.cpp` loads before requesting the bus name and exits non-zero naming the path. Slice 1b keeps the same `load()` error and replaces the exit with degraded mode. *Alternatives:* leave `load()` unchanged until 1b, or a minimal mode without a verb table — both rejected (design doc, Alternative F).

**D8. Non-UTF-8 is refused, not encoded (H, Q5).** File content, file names, and device strings that are not valid UTF-8 are refused before any hardware change, with bytes escaped as `\xNN`; the backslash is escaped too, so the escape is injective. *Alternatives:* format v2 or replacement characters — rejected for 0.6 compatibility and key collisions.

**D9. Enforcement order: lock → probe → re-read → act.** *Why:* the re-read under the lock closes B10, and probing first lets a fake prober remove the entry and prove the re-read happens.

**D10. Snapshots damaged before this change are documented, not guarded (Q3).** Restoring one can empty or delete a `devmgr-*.conf` file; the safety snapshot undoes it. A heuristic guard was rejected because it misses M3 and blocks legitimate restores.

**D11. Limits.** `validation::kJsonMaxBytes` (1 MiB) applies to snapshots and `state.json`, on write and on read (Q4). The constant does not move.

**D12. Root-safe fault injection.** Write failures use a directory at `<file>.tmp`. Read failures use a directory, a symlink loop, a symlink to `/proc/self/mem` (`EIO`, verified), or a FIFO. Permission failures run in a forked child that drops `CAP_DAC_OVERRIDE` and `CAP_DAC_READ_SEARCH` with `capset` (`tests/support/without_dac.hpp`). This matches the production unit and works as root and as a normal user.

**D13. Testing H with an oracle.** A seeded property test checks `isValidUtf8` against `nlohmann::json::dump()` and checks that `escapeForMessage` output is valid UTF-8 and injective, next to a fixed RFC 3629 boundary table. `formatVersion` (B) uses a fixed table, because a random generator has no oracle there.

## Risks / Trade-offs

- [A bad `state.json` now makes the daemon unavailable; clients show "unreachable" and the CLI exits 4 until slice 1b] → the log names the path and the reason; a README troubleshooting entry explains the fix and the cost of moving the file aside.
- [One non-UTF-8 or unreadable `devmgr-*.conf` blocks every mutating verb, including Enable (M8)] → the error names the file and how to fix it; Enable without a new snapshot is listed as a future improvement.
- [`WrittenNotDurable` has no deterministic test: only a failing directory `fsync` reaches it] → the branch is small, shared by both stores, and stated as untested.
- [`unsupported` now has two meanings] → documented in `docs/COMPATIBILITY-POLICY.md` §2; the read error carries the specific reason.
- [Old snapshots damaged by bug I stay restorable] → documented with the undo path (D10).
- [Up to about nine `fsync` calls per mutating verb instead of six] → mutating verbs are user-driven and rare.

## Migration Plan

No data migration: the formats do not change. Upgrade from 0.6: an existing `state.json` that 0.6 would have quarantined now stops the daemon, and an oversized or unreadable snapshot lists as `unsupported` instead of being quarantined. Downgrade to 0.6: every file this version writes is one 0.6 reads. Rollback: revert the change's commits.

## Open Questions

None. Q1–Q5 and the three reconciliation contradictions were decided by the author on 2026-12-01.
