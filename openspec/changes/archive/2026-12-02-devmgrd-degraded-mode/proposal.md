## Why

Recovery slice 1a (`devmgrd-store-integrity`) closed silent loss of disabled-device records by stopping `devmgrd` at startup whenever `state.json` is unreadable or invalid, which leaves clients seeing an unreachable helper and forces users to inspect daemon logs before they can even list snapshots. Slice 1b replaces that startup exit with a bounded degraded state-store mode on `devmgrd` and fixes the client availability facade (finding B13) so GUI and TUI distinguish a running degraded daemon from an unreachable one without flapping.

## What Changes

- **Daemon degraded state-store mode (`daemon/`):**
  - When `StateStore::load()` fails at startup (unreadable, oversized, invalid JSON, bad shape/entries, or unsupported `version`), `devmgrd` leaves `state.json` byte-for-byte untouched with no `.bad-*` sibling, logs the path and reason, enters degraded state-store mode, skips startup and hotplug enforcement, and still claims `org.devmgr.Manager1`.
  - `StateStore` mutators refuse writes with `Io` while degraded as defense-in-depth.
  - Enforces a deterministic verb-by-state table while degraded (findings B7, M12, M15, M16):
    - `ApiVersion`, `SnapshotList`, and stored-vs-stored `SnapshotDiff(base, target)` continue to work.
    - `ListDisabledDevices` fails with `org.devmgr.Error.Io` naming the degraded `state.json` reason and restart instruction instead of returning a false empty list.
    - All mutating verbs (`SetDeviceEnabled`, `LoadModule`, `UnloadModule`, `BindDriver`, `UnbindDriver`, `SnapshotCreate`, `SnapshotRestore`, `SnapshotDelete`) and live `SnapshotDiff(base, "")` fail with `org.devmgr.Error.Io` after argument/path validation and before criticality guard or polkit authorization, re-checked under `applyMutex_`.
  - Refusal messages never contain unreachable markers, so the CLI maps them to exit `5` (operation failed), not exit `4` (unreachable).
- **Client facade and shared availability classification (`core/`, `app/`, `cli/` — finding B13):**
  - Share `core::isDaemonUnreachableError(const core::Error&)` between `cli/` and `app/` so both agree on unreachable transport errors versus daemon-answered errors.
  - Add `UnavailabilityKind::Degraded` to `core/backend_wording` with a calm, machine-free shared sentence for `devmgrd` (`Device service state store degraded — repair state.json and restart.`) at warning severity (never danger), while preserving the verbatim daemon error in `note.diagnostic` for GUI `Details` / TUI `i` disclosure and once-per-transition logging.
  - Separate daemon reachability from daemon state-store degradation inside `ApplicationFacade` so a failed `ListDisabledDevices` from a running degraded daemon records `Degraded` instead of `Unreachable`, and a subsequent successful `SnapshotList` does not clear it or cause banner/action flapping.
- **Docs and compatibility policy (finding M16):**
  - Record the compatibility ruling for `ListDisabledDevices` returning `org.devmgr.Error.Io` in `docs/COMPATIBILITY-POLICY.md` (signature and `ApiVersion 4` unchanged).
  - Update `docs/DESIGN.md` §6.1, `README.md`, and `docs/RELEASE-NOTES-TEMPLATE.md` for degraded state-store mode.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `daemon-hardening`: Replace startup exit on unloadable `state.json` with degraded state-store mode, enforcement pause, and the degraded verb-by-state refusal rules including `ListDisabledDevices`.
- `snapshot-ipc`: Specify degraded state-store behavior for snapshot verbs (`SnapshotList` and stored-vs-stored `SnapshotDiff` stay available; live `SnapshotDiff`, `SnapshotCreate`, `SnapshotRestore`, and `SnapshotDelete` fail with `Io` and CLI exit `5`).
- `backend-availability`: Add `degraded` availability kind for `devmgrd`, separate daemon-answered degradation from transport unreachability, and prevent flapping when other daemon reads succeed.

## Impact

- **Code:** `daemon/` (`state_store`, `enforcement_service`, `request_processor`, `manager_adaptor`, `main`), `core/` (`backend_wording`), `app/` (`backend_status_vm`, `application_facade`), `cli/` (`cli.cpp` sharing `isDaemonUnreachableError`). No D-Bus signature, `ApiVersion`, snapshot format, or polkit policy change.
- **Tests:** Updates to `test_state_store`, `test_enforcement_service`, `test_request_processor`, `test_ipc_round_trip`, `test_backend_wording`, `test_backend_status_vm`, `test_backend_parity`, `test_application_facade`, `test_snapshots_vm`, `test_cli`, plus GUI/TUI availability tests confirming degraded vs unreachable parity.
- **Docs:** `docs/COMPATIBILITY-POLICY.md`, `docs/DESIGN.md` §6.1, `README.md`, `docs/RELEASE-NOTES-TEMPLATE.md`.
- **Dependencies:** None added.
- **Sequencing:** Completes recovery slice 1b, unblocking preflight gate 0.1 of `diag-views`.
