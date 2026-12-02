## 1. Core degraded wording and shared unreachable classifier

- [x] 1.1 Add RED unit tests in `tests/unit/test_backend_wording.cpp` and `tests/unit/test_backend_parity.cpp` covering `UnavailabilityKind::Degraded`, `unavailabilityText(BackendId::Devmgrd, UnavailabilityKind::Degraded)`, `noteRole(UnavailabilityKind::Degraded, false/true)` (Warning, never Danger), and `core::isDaemonUnreachableError` distinguishing transport/activation errors from daemon-answered `Io` store errors.
- [x] 1.2 Implement `UnavailabilityKind::Degraded`, the degraded table entry, and `core::isDaemonUnreachableError` in `core/include/devmgr/core/backend_wording.hpp` and `core/src/backend_wording.cpp`; update `cli/src/cli.cpp` to call `core::isDaemonUnreachableError` and add a CLI exit-code test confirming degraded `state.json` refusals exit 5 (not 4).
- [x] 1.3 Update `app/include/devmgr/app/backend_status_vm.hpp` and `app/src/backend_status_vm.cpp` for `UnavailabilityKind::Degraded` (`noteRole`, `kindLabel`, and explicit-kind `observe` overload) and add tests in `tests/unit/test_backend_status_vm.cpp`.

## 2. Daemon degraded state-store mode and verb table

- [x] 2.1 Add RED unit tests in `tests/unit/test_state_store.cpp` and `tests/unit/test_enforcement_service.cpp` covering `StateStore::isDegraded()`, `loadError()`, `degradedError()`, mutator refusal while degraded (leaving disk/memory untouched), and `EnforcementService::sweep()`/`onHotplug()` no-op while degraded.
- [x] 2.2 Implement degraded state tracking and defensive mutator refusal in `daemon/include/devmgr/daemon/state_store.hpp` and `daemon/src/state_store.cpp`, and degraded guards in `daemon/src/enforcement_service.cpp`.
- [x] 2.3 Add RED unit tests in `tests/unit/test_request_processor.cpp` covering the complete degraded verb-by-state table (M12, B7, M15, M16): `listDisabledDevices()` returns `Io`, all mutating verbs and live `snapshotDiff(base, "")` refuse with `Io` after arg/path validation and before guard/polkit, while `snapshotList()` and stored-vs-stored `snapshotDiff(base, target)` succeed.
- [x] 2.4 Update `daemon/include/devmgr/daemon/request_processor.hpp`, `daemon/src/request_processor.cpp`, `daemon/src/manager_adaptor.cpp`, and `daemon/src/main.cpp` so `devmgrd` starts in degraded state-store mode when `StateStore::load()` fails (leaving `state.json` untouched, skipping startup sweep, claiming the bus name, and enforcing the verb table).
- [x] 2.5 Update `tests/ipc/test_ipc_round_trip.cpp` to verify end-to-end degraded startup on a private session bus: `devmgrd` stays running and owns `org.devmgr.Manager1`, `state.json` is byte-identical with no `.bad-*` sibling, `ListDisabledDevices` / mutating verbs / live diff fail with `Io` (CLI exit 5), and `SnapshotList` + stored-vs-stored `SnapshotDiff` succeed (CLI exit 0).

## 3. Client facade B13 fix and cross-surface parity

- [x] 3.1 Add RED tests in `tests/unit/test_application_facade.cpp`, `tests/unit/test_snapshots_vm.cpp`, `gui/tests/test_main_window.cpp`, and `tui/tests/test_backend_availability_render.cpp` verifying that a daemon-answered `ListDisabledDevices` `Io` error records `Devmgrd` as `Degraded` (not `Unreachable`), does not flap when `refreshSnapshots()` succeeds, preserves verbatim diagnostic text in disclosure, renders the identical degraded sentence on GUI and TUI, and clears when `ListDisabledDevices` recovers.
- [x] 3.2 Update `app/include/devmgr/app/application_facade.hpp` and `app/src/application_facade.cpp` to track transport unreachability and daemon state-store degradation separately, classify reads with `core::isDaemonUnreachableError`, and keep `Degraded` active across successful `refreshSnapshots()` calls until `listDisabledDevices()` succeeds.

## 4. Docs, validation, and integration gate

- [x] 4.1 Update `docs/COMPATIBILITY-POLICY.md` (M16 ruling for `ListDisabledDevices` returning `org.devmgr.Error.Io` when degraded), `docs/DESIGN.md` §6.1 (add `devmgrd | degraded` row), `README.md`, and `docs/RELEASE-NOTES-TEMPLATE.md`.
- [x] 4.2 Run full host builds and test suites (`build` and `build/nosdbus`, including `devmgr_ipc`, `devmgr_gui_tests`, `devmgr_tui_tests`, `devmgr_cli_tests`, `devmgr_tests`, `native_property_key_guard`), `scripts/check-format.sh`, and `openspec validate devmgrd-degraded-mode --strict`. Archive `devmgrd-degraded-mode` and commit cleanly on `feat/diag-views`.
