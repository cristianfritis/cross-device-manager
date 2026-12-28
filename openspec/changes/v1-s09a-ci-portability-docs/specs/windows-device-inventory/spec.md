## MODIFIED Requirements

### Requirement: Windows supplies a read-only backend set
The Windows platform backend SHALL implement device enumeration, hotplug notification, and system information, and SHALL NOT implement device control, driver management, the privileged channel, update providers, criticality probing, or kernel log reading. The unimplemented interfaces SHALL be supplied as refusing implementations and SHALL be reported as unimplemented by the capability descriptor.

#### Scenario: Capability descriptor reflects the read-only set
- **WHEN** the backend set is created on Windows
- **THEN** the descriptor reports device enumeration, hotplug, and system information as implemented, and reports device control, driver management, privileged channel, update providers, criticality probing, and `kernelLog` as not implemented

#### Scenario: No mutation or unsupported privileged read is reachable
- **WHEN** the application runs on Windows
- **THEN** no code path can enable, disable, bind, unbind, load, unload, install, snapshot, diff snapshots, or read Linux kernel device logs, and every such call — including `privileged.snapshotDiff()`, `privileged.readDeviceLogs()`, and `kernelLog.readDeviceLogs()` — returns `Unsupported` without contacting the operating system

## ADDED Requirements

### Requirement: Windows CI executes read-only CLI and GUI smoke commands
The Windows CI workflow SHALL build with GUI enabled and execute a read-only smoke sequence covering `devmgr.exe devices list`, `devmgr.exe devices drivers`, `devmgr.exe doctor --json`, `devmgr.exe report --format json`, `devmgr.exe history list`, and `devmgr-gui.exe --version` / `--self-test` without requiring a daemon or mutating system state.

#### Scenario: Windows CI smoke passes on a standard runner
- **WHEN** the `windows-build-and-test` CI job completes build and `ctest`
- **THEN** each read-only CLI and GUI smoke invocation exits cleanly without crashing or attempting privileged mutations
