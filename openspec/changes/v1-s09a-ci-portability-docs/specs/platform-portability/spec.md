## MODIFIED Requirements

### Requirement: Capabilities are declared, not discovered by attempting
The backend set SHALL be accompanied by a capability descriptor stating, per interface (including `kernelLog`), whether the running platform supplies a real implementation. Presentation code that decides whether to offer a verb, populate a view, or show a tab's contents SHALL read that descriptor. It SHALL NOT determine capability by calling a backend and inspecting the failure.

#### Scenario: An unsupported verb is never offered
- **WHEN** the capability descriptor reports that device control is not implemented on the running platform
- **THEN** the enable/disable verb is not offered to the user, and no call to the device controller is made in order to reach that conclusion

#### Scenario: Descriptor and implementations agree
- **WHEN** the capability descriptor reports an interface (including `kernelLog`) as implemented
- **THEN** the corresponding backend in the set is a real implementation, and when it reports the interface as not implemented the backend is the refusing implementation

### Requirement: The build gates targets on capability, not on operating system
Build inclusion of each target SHALL be conditioned on the capability it requires — a platform backend exists, a GUI toolkit is present, a privileged-channel transport is present — rather than on an operating-system test. The platform backend selection SHALL auto-detect from the host, SHALL be overridable, and SHALL accept a value meaning no platform backend. Linux integration tests that link Linux platform libraries SHALL NOT be added when the selected platform backend is not `linux`, even if Linux test dependencies such as `umockdev` are installed on the host.

#### Scenario: Configuring with no platform backend succeeds even when integration tests are requested with `umockdev` present
- **WHEN** the project is configured cleanly with `-DDEVMGR_PLATFORM=none -DDEVMGR_BUILD_INTEGRATION_TESTS=ON` on a host where `umockdev-1.0` is genuinely present (`pkg-config --exists umockdev-1.0`)
- **THEN** configuration succeeds, `devmgr_integration_tests` is NOT defined in the build graph, nothing defines or links `devmgr_pal_linux`, and the platform-independent libraries and unit tests build and pass

#### Scenario: A GUI-capable non-Linux host builds the GUI
- **WHEN** the project is configured on a host that has a platform backend and the GUI toolkit but no privileged-channel transport
- **THEN** the GUI and the command-line tool are built, and the daemon and its transport-dependent tests are not

#### Scenario: Linux configurations are unchanged
- **WHEN** the project is configured on Linux in each of its existing configurations
- **THEN** the same set of targets is built as before this change, with the same options

## ADDED Requirements

### Requirement: Capability-gated and cross-platform build presets are declared in `CMakePresets.json`
`CMakePresets.json` SHALL define explicit configure and build presets for `linux-nosdbus` (`DEVMGR_WITH_SDBUS=OFF`), `platform-none` (`DEVMGR_PLATFORM=none`, `DEVMGR_BUILD_GUI=OFF`, `DEVMGR_BUILD_INTEGRATION_TESTS=OFF`), and `windows-release` (`Visual Studio 17 2022`, x64, Release, `DEVMGR_PLATFORM=windows`, `DEVMGR_BUILD_GUI=ON`), alongside existing presets. CI SHALL build and run `ctest` for `linux-nosdbus` (including a clean configure with `sdbus-c++` discovery disabled via `-DCMAKE_DISABLE_FIND_PACKAGE_sdbus-c++=ON`), `platform-none`, and an independent negative control (`-DDEVMGR_PLATFORM=none -DDEVMGR_BUILD_INTEGRATION_TESTS=ON` with `umockdev-1.0` present), and SHALL verify `clang-tidy` executes against the generated `build/linux-debug/compile_commands.json` covering Linux sources and platform-neutral Windows mapper/hotplug sources.

#### Scenario: `linux-nosdbus` preset and clean no-discovery configure exclude `devmgrd` and transport-dependent targets
- **WHEN** `cmake --preset linux-nosdbus` runs AND when a clean configure runs with `-DCMAKE_DISABLE_FIND_PACKAGE_sdbus-c++=ON` (disabling `sdbus-c++` discovery even if installed on the host)
- **THEN** `DEVMGR_WITH_SDBUS` resolves to `OFF`, `devmgrd`, `devmgr_ipc_tests`, `devmgr_fwupd_tests`, `devmgr_fake_fwupd`, and `devmgr_fwupd_smoke` do NOT exist in the build graph, and build plus `ctest` pass cleanly

#### Scenario: `platform-none` preset builds and passes tests cleanly
- **WHEN** `cmake --preset platform-none && cmake --build --preset platform-none && ctest --test-dir build/platform-none --output-on-failure` runs
- **THEN** configuration, build, and platform-neutral tests succeed cleanly without referencing nonexistent CMake cache options or linking Linux platform targets

#### Scenario: `clang-tidy` analyzes effective compilation database entries
- **WHEN** the CI `clang-tidy` job runs
- **THEN** it reads `build/linux-debug/compile_commands.json` and verifies that both Linux sources and platform-neutral Windows sources (`windows_device_mapper.cpp`, `windows_hotplug_monitor.cpp`) are analyzed with zero diagnostics

### Requirement: Cross-platform unit and CLI tests avoid POSIX-only headers and hardcoded `/tmp` paths
Unit and CLI tests compiled on Windows and Linux SHALL NOT include POSIX-only headers such as `<unistd.h>`, SHALL NOT call POSIX-only APIs such as `::getpid()`, and SHALL NOT hardcode `/tmp/...` paths. Temporary test directories SHALL be created through a shared cross-platform RAII helper (`ScopedTempDir`) rooted in `std::filesystem::temp_directory_path()` that exclusively acquires a brand-new directory, retries on name collisions, and removes only the directory it created.

#### Scenario: Hardware history and CLI tests compile and pass on MSVC and Linux
- **WHEN** `tests/unit/test_hardware_history.cpp` and `cli/tests/test_cli.cpp` are compiled and executed under MSVC on Windows and under GCC/Clang on Linux
- **THEN** both build cleanly without POSIX headers and clean up their temporary directories on exit

#### Scenario: `ScopedTempDir` retries on collision and never deletes pre-existing directories
- **WHEN** `ScopedTempDir` encounters an already-existing candidate directory during acquisition (verified via a forced-collision test)
- **THEN** it retries until a new directory is exclusively created, removes only its newly created directory on destruction, and leaves the pre-existing colliding directory and its contents intact; if retries are exhausted, it fails without deleting any existing directory
