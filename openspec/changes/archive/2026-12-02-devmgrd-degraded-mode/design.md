## Context

Slice 1a (`devmgrd-store-integrity`, commit `ffa9604`) hardened `devmgrd`'s file I/O and stores and closed silent loss of disabled-device records by exiting non-zero when `state.json` cannot be loaded at startup. That was an explicit staging choice (decision Q1 in `docs/designs/devmgrd-store-integrity.md`): under systemd/OpenRC, clients see an unreachable helper and must check daemon logs before even inspecting existing snapshots.

Slice 1b delivers the planned degraded state-store mode and closes the client-side B13 defect identified during the Goldfish design review: previously, `ApplicationFacade` treated any `ListDisabledDevices` failure as `devmgrd` unreachable (`UnavailabilityKind::Unreachable`), and a subsequent successful `SnapshotList` cleared that flag, causing banner and toolbar/key gating to flap.

## Goals / Non-Goals

**Goals:**
- Keep `devmgrd` running in a bounded degraded state-store mode when `state.json` cannot be loaded at startup, with `state.json` untouched on disk and zero `.bad-*` siblings created.
- Enforce a complete verb-by-state table (M12) that refuses all mutations, live-state diffs, and `ListDisabledDevices` (B7, M16) before criticality guard or polkit prompts (M15), while keeping `ApiVersion`, `SnapshotList`, and stored-vs-stored `SnapshotDiff` operational.
- Distinguish a running degraded daemon from an unreachable daemon in `core` and `app` (B13) without leaking raw diagnostics into primary UI sentences and without flapping when `SnapshotList` succeeds.
- Keep `ApiVersion 4`, D-Bus signatures, snapshot format v1, `state.json` v1, and CLI exit codes (`4` unreachable vs `5` operation failed) unchanged.

**Non-Goals:**
- Automatic exit from degraded mode without restarting `devmgrd` (M10: explicit restart guidance is included in the error text instead of triggering hardware sweeps from read verbs).
- Allowing `SnapshotRestore` while degraded (author decision B7: refuse every new restore while degraded).
- Crash-safe restore commit-point ordering (recovery slice 2) or persistent partial-success banners for Q2 (B19, separate follow-up).
- Any `diag-views` functionality.

## Decisions

1. **Degraded state lives on `StateStore`, checked defensively at both store and processor boundaries.**
   `StateStore::load()` keeps its slice 1a validation and `Result<void>` contract, recording `degradedReason_` under `mutex_` on failure and clearing it on success. Every `StateStore` mutator (`upsert`, `remove`, `replaceAll`, `setGuardSuspended`, `setLastSysfsPath`) returns `WriteOutcome::Kind::NotWritten` with `degradedError()` while degraded, guaranteeing no code path can overwrite an unreadable/invalid `state.json` with empty memory. `EnforcementService::sweep()` and `onHotplug()` return immediately while `store_.isDegraded()`.
   *Alternative considered:* tracking a boolean only in `RequestProcessor`. Rejected because `EnforcementService` and direct `StateStore` callers would lack defense-in-depth.

2. **Verb-by-state table and check placement (M12, B7, M15, M16).**
   - `ApiVersion`, `SnapshotList`, and `SnapshotDiff(base, target)` with non-empty `target` run normally while degraded.
   - `ListDisabledDevices` changes `RequestProcessor::listDisabledDevices()` to return `core::Result<std::vector<core::DisabledDeviceEntry>>` and `ManagerAdaptor` unwraps via `valueOrThrow(...)`, throwing `org.devmgr.Error.Io` when degraded. The D-Bus signature `() -> aa{sv}` is unchanged (compatibility ruling recorded in `docs/COMPATIBILITY-POLICY.md` per M16).
   - `SnapshotDiff(base, "")` (live state) refuses with `Io` after argument validation because live capture would read empty degraded memory.
   - All mutating verbs (`SetDeviceEnabled`, `LoadModule`, `UnloadModule`, `BindDriver`, `UnbindDriver`, `SnapshotCreate`, `SnapshotRestore`, `SnapshotDelete`) check `store_.isDegraded()` **after** argument and path validation (`validation::*`, `canonicalContained`) and **before** criticality guard or polkit authorization, then re-check under `applyMutex_`. Keeping argument/path validation first preserves IPC readiness probes (`SetDeviceEnabled` on a non-existent path → `NotFound`) and `InvalidArgs` contracts while preventing useless polkit prompts (M15).
   - The refusal message format is `"state.json could not be loaded (" + reason + "); repair or restore the file and restart devmgrd"`, containing zero unreachable markers so the CLI maps it to exit `5` (`kFailed`).

3. **Shared transport-unreachability classifier in `core` + explicit `UnavailabilityKind::Degraded` (B13).**
   - Move `isDaemonUnreachableError(const core::Error&)` from `cli/src/cli.cpp` into `core/backend_wording` so `cli/` and `app/` share one exact definition of transport/activation failure vs daemon-answered failure.
   - Add `UnavailabilityKind::Degraded` to `core/backend_wording` with the table sentence `"Device service state store degraded — repair state.json and restart."` (`Warning` role, never `Danger`, zero leak markers). Keep `kindFor(Error::Code)` unchanged so existing code-only callers and parity invariants remain intact.
   - Add `BackendStatusVM::observe(BackendId, UnavailabilityKind, std::string diagnostic)` so `ApplicationFacade` can record `Degraded` explicitly while preserving once-per-transition logging and verbatim `note.diagnostic` behind GUI `Details` / TUI `i`.

4. **Non-flapping daemon state in `ApplicationFacade` (B13).**
   Track transport unreachability (`daemonUnreachableError_`) and state-store degradation (`daemonDegradedError_`) separately inside `ApplicationFacade`:
   - `refresh()` (`listDisabledDevices()`): success clears both; unreachable error sets `daemonUnreachableError_` (clears degraded) → `Unreachable`; daemon-answered error clears `daemonUnreachableError_` and sets `daemonDegradedError_` → `Degraded`. Live sysfs enumeration still populates the Devices list.
   - `refreshSnapshots()` (`snapshotList()`): success clears only `daemonUnreachableError_`, leaving `daemonDegradedError_` intact so the banner and verb gates never flap when snapshots load cleanly from a degraded daemon. Failure classifies via `isDaemonUnreachableError()` identically.
   - `daemonAvailability()` returns `daemonUnreachableError_` if present, else `daemonDegradedError_`, preserving VM empty-state suppression semantics.
   - Because GUI (`MainWindow`) and TUI (`tui_app`) already read `BackendStatusVM::noteFor(Devmgrd, ...)`, both surfaces gain the exact degraded sentence, warning severity, raw diagnostic disclosure, and consistent mutation gating with zero duplicated frontend logic.

## Risks / Trade-offs

- **Old clients calling `ListDisabledDevices` against a degraded daemon** → An older client sees `org.devmgr.Error.Io` instead of an empty list, preventing false "nothing is disabled" display. Documented in `docs/COMPATIBILITY-POLICY.md` (M16).
- **Restart required after fixing `state.json`** → Intentional trade-off (M10): avoids running hardware enforcement sweeps as a side effect of read calls; the error text and UI sentence explicitly instruct restarting `devmgrd`.
- **Snapshot diff in GUI/TUI while degraded** → Both UIs only issue live diffs (`target == ""`), which are refused while degraded, so gating the diff verb on `Devmgrd` availability stays accurate; CLI users can still run stored-vs-stored `devmgr snapshot diff <a> <b>`.

## Migration Plan

No format or wire migration. Upgraded systems whose `state.json` is unreadable or invalid will now start `devmgrd` in degraded state-store mode instead of exiting non-zero; `state.json` remains untouched. Rollback reverts the commits with no on-disk changes.
