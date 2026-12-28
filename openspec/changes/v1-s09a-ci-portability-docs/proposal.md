## Why

On baseline `feat/diag-views` (`4fde29c`), `tests/unit/test_hardware_history.cpp` includes POSIX-only `<unistd.h>` and `::getpid()`, `cli/tests/test_cli.cpp:1396` hardcodes `/tmp/...`, `CMakePresets.json` lacks the `linux-nosdbus`, `platform-none`, and `windows-release` build presets needed to validate Linux capability-gated builds and Windows Read-Only Preview, `CMakeLists.txt:147-149` breaks `DEVMGR_PLATFORM=none` when `umockdev` is installed, Windows refusal tests omit `kernelLog`/`snapshotDiff`/`readDeviceLogs`, and repository support/compatibility/backlog/signing docs have drifted from HEAD. Fixing CI portability, capability-gated presets, Windows refusal coverage, and documentation accuracy first provides a reliable baseline before implementing slices `S10`–`S12` and `S09b`.

## What Changes

- Add `linux-nosdbus`, `platform-none`, and `windows-release` configure/build presets to `CMakePresets.json`, and gate `add_subdirectory(tests/integration)` in `CMakeLists.txt` on `DEVMGR_PLATFORM STREQUAL "linux"` in addition to `DEVMGR_BUILD_INTEGRATION_TESTS` so `DEVMGR_PLATFORM=none` builds cleanly even when `umockdev` is present.
- Introduce a cross-platform RAII `ScopedTempDir` helper (`tests/fakes/scoped_temp_dir.hpp`) that exclusively acquires a newly created directory, retries on name collisions, and deletes only the directory it created; add a dedicated unit test (`tests/unit/test_scoped_temp_dir.cpp`) exercising forced collisions, and migrate `tests/unit/test_hardware_history.cpp` and `cli/tests/test_cli.cpp` off `<unistd.h>`, `::getpid()`, and hardcoded `/tmp/...` paths so Windows MSVC compiles and passes `ctest` cleanly.
- Extend `tests/fakes/backend_capability_invariant.hpp` and `tests/unit/test_windows_platform_backends.cpp` to verify `caps.kernelLog` (`false` on Windows) and `Unsupported` refusal for `privileged.snapshotDiff()`, `privileged.readDeviceLogs()`, and `kernelLog.readDeviceLogs()`.
- Expand `.github/workflows/ci.yml` to build and test `linux-nosdbus` (verifying `DEVMGR_WITH_SDBUS=OFF`, clean configuration with `sdbus-c++` discovery disabled via `-DCMAKE_DISABLE_FIND_PACKAGE_sdbus-c++=ON`, and absence of `devmgrd` and transport-dependent targets), `platform-none`, an independent negative control (`-DDEVMGR_PLATFORM=none -DDEVMGR_BUILD_INTEGRATION_TESTS=ON` with `umockdev-1.0` genuinely present, verifying absence of `devmgr_integration_tests` and `devmgr_pal_linux`), verified `clang-tidy` coverage of `build/linux-debug/compile_commands.json` (Linux sources plus platform-neutral Windows mapper/hotplug sources), and an expanded `windows-build-and-test` smoke sequence (`devices list`, `devices drivers`, `doctor --json`, `report --format json`, `history list`, and `devmgr-gui.exe --version` / `--self-test`).
- Reconcile `docs/BACKLOG.md`, `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, and `packaging/signing/README.md` against baseline `4fde29c`: distinguish `S08` (automated contracts done; real `G1–G8` qualification pending in `S09b`), mark `A02`/`A03` as implemented with hardening pending in `S10–S12`, align `NEXT-S09..S12`, document committed key `8AFE327527D603BC`, replace the unverified Alpine/musl claim with the Gentoo/glibc+Qt6 OpenRC v1.0 target subject to `G6`, record Windows 10 1607/1809 Read-Only Preview floors, document D-Bus `ApiVersion 5`, and document v2 JSON/history schemas strictly as **planned** (not existing behavior).

## Capabilities

### New Capabilities

*(None — `S09a` adds no new product surfaces, daemons, stores, D-Bus verbs, or user-facing features.)*

### Modified Capabilities

- `platform-portability`: Enforce `DEVMGR_PLATFORM=none` capability gating even when Linux integration-test dependencies (`umockdev`) are installed, add reproducible capability-gated CMake presets (`linux-nosdbus`, `platform-none`, `windows-release`), verify `kernelLog` in the capability-descriptor/backend-set invariant, and enforce cross-platform unit/CLI tests without POSIX-only headers or `/tmp` literals.
- `windows-device-inventory`: Extend read-only refusal verification to `kernelLog`, `privileged.snapshotDiff()`, and `privileged.readDeviceLogs()`, and enforce an expanded native Windows CLI/GUI smoke sequence in CI.
- `beta-docs`: Reconcile repository support, compatibility, backlog, and signing documentation with baseline `4fde29c` (D-Bus `ApiVersion 5`, Gentoo/glibc+Qt6 OpenRC target without unverified Alpine/musl claims, Windows Read-Only Preview floors, and committed minisign key ID `8AFE327527D603BC`).

## Impact

- **Build & CI:** `CMakePresets.json`, `CMakeLists.txt`, `.github/workflows/ci.yml`.
- **Tests:** `tests/fakes/scoped_temp_dir.hpp` (new), `tests/unit/test_scoped_temp_dir.cpp` (new), `tests/CMakeLists.txt`, `tests/fakes/backend_capability_invariant.hpp`, `tests/unit/test_hardware_history.cpp`, `tests/unit/test_windows_platform_backends.cpp`, `cli/tests/test_cli.cpp`.
- **Docs:** `docs/BACKLOG.md`, `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, `packaging/signing/README.md`.
- **Out of Scope / Unchanged:** Zero production C++ behavior changes, zero changes to `DeviceKey`/`stableId`/`ApiVersion 5`, zero new UI tabs/stores/services/Polkit rules, zero release-workflow (`release.yml`) or OpenRC/packaging changes (deferred to `S10`–`S12` and `S09b` per `docs/designs/v1.0-closure.md` Rev 5.1).
