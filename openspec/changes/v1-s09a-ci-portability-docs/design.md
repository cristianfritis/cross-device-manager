## Context

This change is Slice `S09a` of the five-slice v1.0 closure sequence (`S09a -> S10 -> S11 -> S12 -> S09b`) specified in `docs/designs/v1.0-closure.md` (Revision 5.1, baseline `feat/diag-views` @ `4fde29c`).

Static inspection of HEAD `4fde29c` confirmed five concrete CI/portability/documentation defects that block reliable execution of subsequent slices:
1. `tests/unit/test_hardware_history.cpp:1,17` includes `<unistd.h>` and calls `::getpid()` unconditionally, which fails MSVC compilation; `cli/tests/test_cli.cpp:1396` hardcodes `/tmp/devmgr-cli-hist-...`.
2. `CMakePresets.json:4-42` defines only `linux-debug`, `linux-packaged`, and `windows-debug`, omitting reproducible presets for `DEVMGR_WITH_SDBUS=OFF`, `DEVMGR_PLATFORM=none`, and Windows Release builds.
3. `CMakeLists.txt:147-149` adds `tests/integration` (which links `devmgr_pal_linux`) whenever `DEVMGR_BUILD_INTEGRATION_TESTS` is enabled, breaking `DEVMGR_PLATFORM=none` builds when `umockdev` is installed in the container.
4. `tests/fakes/backend_capability_invariant.hpp` omits `caps.kernelLog`, and `tests/unit/test_windows_platform_backends.cpp` omits `caps.kernelLog`, `privileged.snapshotDiff()`, `privileged.readDeviceLogs()`, and `kernelLog.readDeviceLogs()` refusal assertions; `.github/workflows/ci.yml:139-152` runs only a narrow Windows CLI smoke.
5. `docs/BACKLOG.md`, `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, and `packaging/signing/README.md` disagree with HEAD (`ApiVersion` stopped at `4` instead of `5`, unverified Alpine/musl support claim, stale signing-key note vs committed `8AFE327527D603BC`, and stale `S08`/`A02`/`A03` statuses).

## Goals / Non-Goals

**Goals:**
- Provide reproducible CMake configure/build presets (`linux-nosdbus`, `platform-none`, `windows-release`) and fix `CMakeLists.txt:147-149` so `DEVMGR_PLATFORM=none` configures, builds, and passes `ctest` cleanly even when Linux integration-test packages (`umockdev`) are present.
- Eliminate POSIX-only headers and `/tmp` literals from cross-platform tests via a shared RAII `ScopedTempDir` helper (`tests/fakes/scoped_temp_dir.hpp`).
- Enforce complete capability-descriptor and read-only refusal coverage on Windows, including `kernelLog`, `privileged.snapshotDiff()`, and `privileged.readDeviceLogs()`.
- Expand `.github/workflows/ci.yml` to exercise `linux-nosdbus`, `platform-none`, verified `clang-tidy` coverage of Linux + platform-neutral Windows sources, and an expanded Windows CLI/GUI smoke run.
- Reconcile `docs/BACKLOG.md`, `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, and `packaging/signing/README.md` with HEAD `4fde29c`.

**Non-Goals:**
- No production C++ behavior changes (`core`, `app`, `daemon`, `cli`, `gui`, `tui`, `platform/*` remain untouched).
- No changes to `DeviceKey`, `stableId`, `state.json`, snapshot schemas, or D-Bus `ApiVersion 5`.
- No release pipeline (`release.yml`), packaging scriptlet, OpenRC VM, or `OQ-1` static `libsystemd` pinning work (deferred to `S09b`).
- No `Evidence<T>`, passive D-Bus probing, private file store, or history v2 work (deferred to `S10`–`S12`).

## Decisions

### 1. Explicit CMake Presets, Independent Negative Control & Clean No-Discovery Verification
- **Decision:** Add `linux-nosdbus`, `platform-none`, and `windows-release` directly to `CMakePresets.json` (both `configurePresets` and `buildPresets`), guard `add_subdirectory(tests/integration)` in `CMakeLists.txt:147-149` with `DEVMGR_BUILD_INTEGRATION_TESTS AND DEVMGR_PLATFORM STREQUAL "linux"`, and run two explicit negative controls beyond the presets:
  1. **Platform-none integration-test negative control:** Configure a clean build directory with `-DDEVMGR_PLATFORM=none -DDEVMGR_BUILD_INTEGRATION_TESTS=ON` in an environment where `umockdev-1.0` IS genuinely present (`pkg-config --exists umockdev-1.0`), asserting that `devmgr_integration_tests` and `devmgr_pal_linux` are absent from the generated targets. Because the `platform-none` preset explicitly sets `DEVMGR_BUILD_INTEGRATION_TESTS=OFF`, the preset alone would not catch a regression in the `CMakeLists.txt` guard.
  2. **Clean `sdbus-c++` no-discovery check:** Beyond `cmake --preset linux-nosdbus` (which forces `DEVMGR_WITH_SDBUS=OFF`), configure a clean build directory with `-DCMAKE_DISABLE_FIND_PACKAGE_sdbus-c++=ON` (without forcing `DEVMGR_WITH_SDBUS` manually), verifying `DEVMGR_WITH_SDBUS:BOOL=OFF` in `CMakeCache.txt`, absence of `devmgrd`, `devmgr_ipc_tests`, `devmgr_fwupd_tests`, `devmgr_fake_fwupd`, and `devmgr_fwupd_smoke` in the build targets, and a green build + `ctest`. This avoids relying solely on a container with `sdbus-c++` preinstalled as proof of absence.
- **Alternative Considered:** Relying only on `cmake --preset platform-none` and `cmake --preset linux-nosdbus`. Rejected because `platform-none` hides `DEVMGR_BUILD_INTEGRATION_TESTS=ON` regressions and `linux-nosdbus` alone does not prove `find_package(sdbus-c++ 2 QUIET)` absence works cleanly.

### 2. Exclusive-Acquisition RAII `ScopedTempDir` Helper (`tests/fakes/scoped_temp_dir.hpp`)
- **Decision:** Create a header-only `devmgr::test::ScopedTempDir` rooted in `std::filesystem::temp_directory_path()` that acquires its directory exclusively via `std::filesystem::create_directory(candidate, ec)` (which succeeds and returns `true` only if `candidate` did not already exist), retries bounded attempts on name collision, records ownership (`owned_ = true`) only when it actually created the directory, and removes only the owned directory in its destructor (never removing a pre-existing colliding directory or an unowned path). Expose a deterministic name-generator entry point (`createWithGenerator`) so `tests/unit/test_scoped_temp_dir.cpp` deterministically forces collisions and verifies that pre-existing directories and their contents remain untouched while the newly acquired directory is cleaned up.
- **Rationale:** Uses only standard C++20 (`<filesystem>`, `<chrono>`, `<atomic>`, `<random>`, `<functional>`, `<stdexcept>` — zero `<unistd.h>`, zero `::getpid()`, zero `/tmp` literals), works identically on Linux and MSVC Windows, and eliminates probabilistic-suffix assumptions.
- **Alternative Considered:** Relying on a probabilistic suffix without verifying exclusive directory creation, or adding `#ifdef _WIN32` guards around `<unistd.h>`/`_getpid()`. Rejected because unchecked creation can collide with and destroy an unrelated pre-existing directory, and `#ifdef`s violate test portability.

### 3. Explicit `clang-tidy` `compile_commands.json` Coverage Check
- **Decision:** Verify in `ci.yml` that the `clang-tidy` job consumes the actual generated `build/linux-debug/compile_commands.json` and that platform-neutral Windows files compiled on Linux (`platform/windows/src/windows_device_mapper.cpp`, `platform/windows/src/windows_hotplug_monitor.cpp`) are present in that compilation database and linted.
- **Rationale:** Prevents silent lint skipping when files are added or build directories change.

### 4. Truthful Documentation Floor Before `S09b`
- **Decision:** Update `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, `docs/BACKLOG.md`, and `packaging/signing/README.md` in `S09a` to reflect exact HEAD reality:
  - `S08`: automated contracts done; real `G1–G8` release qualification pending in `S09b`.
  - `A02`/`A03`: initial implementation present; security/privacy/identity/evidence hardening pending in `S10–S12`.
  - `v2` unprivileged CLI JSON and local history schemas: explicitly documented as **planned** contracts (not existing HEAD behavior).
  - Gentoo/glibc+Qt6 OpenRC v1.0 target subject to `G6` (zero Alpine/musl claim), Windows 10 1607/1809 Read-Only Preview floors, D-Bus `ApiVersion 5`, and committed minisign key `8AFE327527D603BC`.
- **Rationale:** Removes factual contradictions immediately without prematurely claiming `S10`–`S12` or `S09b` features or qualification gates as completed.

## Risks / Trade-offs

- **[Risk] `windows-release` preset added in `S09a` is not yet wired to a Stage 1a release upload until `S09b`** → **Mitigation:** Document that `windows-release` in `S09a` establishes the reproducible Release configure/build preset and validate `windows-debug` (with GUI) in `S09a` CI; Stage 1a private `windeployqt` bundle upload stays scoped to `S09b`.
- **[Risk] `devmgr-gui.exe --self-test` may require a headless Qt platform plugin (`QT_QPA_PLATFORM=offscreen`) on GitHub Actions `windows-latest` runners** → **Mitigation:** Verify `--version` and `--self-test` under the runner's Qt deployment environment (`PATH` including vcpkg Qt6 DLLs / `QT_QPA_PLATFORM=offscreen` where needed) during `S09a` CI validation, failing loudly if the binary crashes or exits non-zero.
- **[Risk] `docs/COMPATIBILITY-POLICY.md` documents v2 JSON/history schema policy before `S10`–`S12` ship v2 emitters** → **Mitigation:** Label v2 unprivileged JSON/history contracts explicitly as the planned v1.0 schema versioning rule (distinguishing implemented v1 from planned v2) so docs never misrepresent HEAD behavior.

## Migration Plan

No user data, daemon state, or installed service migration is required. All changes are additive CI/build/test/documentation updates. Rollback is a standard git revert of the `S09a` commits.

## Open Questions

None. All `S09a` contracts and merge gates are closed; `OQ-1` applies strictly to `S09b`.
