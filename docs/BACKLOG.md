# Backlog & v1.0 Prioritized Roadmap

* **Updated:** 2026-12-27
* **Baseline:** `feat/diag-views` @ `4fde29c` (after `gui-tui-native-polish` `6ff079e`, `diag-views` `b9ace09`, recovery slices 1a/1b `ffa9604`/`88e58ec`, and S01–S08/A01–A03/A08/A12 commits). Declared version `0.6.0-beta.2`.
* **References:**
  * v1.0 closure design (`NEXT-S09..S12`, slices `S09a -> S10 -> S11 -> S12 -> S09b`): `docs/designs/v1.0-closure.md` (Rev 5.1)
  * Detailed v1.0 brainstorm analysis: `docs/designs/roadmap-v1.0-brainstorm-2026-12-27.md`
  * Recovery contract (slices 1a, 1b, 2 / B20): `docs/designs/devmgrd-store-integrity-brief.md`, `docs/designs/devmgrd-store-integrity.md`
  * Read-only diagnostics (`diag-views`, `diag-hardware`, `diag-kmsg`, `diag-kmsg-follow`): `docs/designs/read-only-hardware-diagnostics.md`
* **Main inspirations:**
  * [QLinuxDeviceManager](https://github.com/birdie-github/QLinuxDeviceManager)
  * [Linux Device Manager (LDM)](https://github.com/getldm/linux-device-manager)
  * [hw-probe](https://github.com/linuxhw/hw-probe)
  * [Windows Device Manager error messages](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/device-manager-error-messages)

---

## Prioritized Roadmap

### S — Mandatory before v1.0 launch (8)

| Priority | Item | Status | Notes / Evidence |
|---|---|---|---|
| S01 | Close and verify current GUI/TUI native polish | **Done (Linux verified; Windows CI pending)** | Committed in `6ff079e` (`openspec/changes/gui-tui-native-polish`). Linux `linux-debug` (962/962) and `nosdbus` pass; clang-format clean. |
| S02 | Crash-safe snapshot restore on interruption (B20) | **Done** | Committed in `42dd0d4`: commit-point order (`capture -> safety snapshot -> stale tmp cleanup -> modprobe writeback -> re-enable -> state.json replaceAll -> re-apply`), idempotent rerun, M1 recency-based safety retention, startup `.tmp` cleanup. |
| S03 | Post-action real-state verification & critical device guards | **Done** | Bounded post-write sysfs read-back verification for `authorized` and driver bind/unbind/probe (disconnect vs convergence mismatch), mounted block filesystem protection, headless sole-NIC guard, fail-closed incomplete criticality evidence, `slaves/` cycle guard, and post-auth guard re-check under `applyMutex_`. |
| S04 | Reliable topology, functional deduplication & hotplug | **Done** | Ancestor walk to nearest modeled subsystem in `udev_device_mapper.cpp` (preserving `stableId`), sysfs path-prefix parent fallback in `device_grouping.cpp`, `nativeId` deduplication in `UdevDeviceEnumerator` and `DeviceService::applyEnumeration`/`applyDelta` (re-keying without duplicates), `nativeId`-keyed burst coalescing in `HotplugService`, and `ENOBUFS` netlink overrun recovery in `UdevHotplugMonitor`. |
| S05 | Driver, PCIe, IOMMU & Windows problem-code diagnostics | **Done** | Implemented pure core diagnostics (`core/diagnostics.hpp`), Linux sysfs PCIe/IOMMU/kmod readers with per-pass caching, Windows `CM_PROB_*` problem-code catalog & `DEVPKEY_PciDevice_*` link mapping, `DeviceDetailVM` Diagnostics section, JSON schema, and CLI `devices show` output. |
| S06 | Device-correlated kernel logs (`/dev/kmsg`) | **Done** | Implemented pure `/dev/kmsg` parser & A.4 cursor accumulator (`core/kernel_log.hpp`), `pal::IKernelLog`, Linux `KmsgReader` with bounded sysfs child-node key-set walk, D-Bus ApiVersion 5 `ReadDeviceLogs` + B3 path validation + `org.devmgr.read-kernel-log` (`CAP_SYSLOG`), `ApplicationFacade` direct-then-daemon fallback, `DeviceLogVM` (5000-record client cap), CLI `devices log`, and on-demand GUI/TUI kernel log panes. |
| S07 | Diagnostic & rescue CLI (works without GUI/daemon) | **Done** | Added `devmgr doctor [--json]` (system posture, capabilities, daemon reachability/degraded status, local device/PCIe/problem/unbound-driver summary, update provider availability) usable without GUI or daemon, alongside `devices list/show/log` and `snapshot ...`. |
| S08 | Packaging, signing, compatibility & upgrade tests | **Automated contracts done; real `G1–G8` release qualification pending (`S09b`)** | Added `scripts/verify-packaging-contracts.sh` wired into CTest (`packaging_contract_guard`), updated `test/vm/phase8-sandbox-smoke.sh` for S06 `CAP_SYSLOG`/`/dev/kmsg` & `devmgr doctor`, and documented v1.0 packaging/signing/upgrade & Windows Read-Only Preview policy in `docs/PLATFORM-SUPPORT.md`. End-to-end release pipeline gating, bidirectional RPM/OpenRC VM execution, native Windows smoke, and signature verification remain tracked in `NEXT-S09` (`S09b`). |

### NEXT-S — v1.0 Closure Hardening & Release Qualification (`S09a -> S10 -> S11 -> S12 -> S09b`)

| Priority | Slice(s) | Status | Scope |
|---|---|---|---|
| NEXT-S09 | `S09a` (CI/presets/docs), `S09b` (release/OpenRC/VM gates) | **`S09a` active; `S09b` blocked on `OQ-1`** | `S09a`: cross-platform test portability, capability-gated CMake presets (`linux-nosdbus`, `platform-none`, `windows-release`) + negative controls, Windows refusal/smoke CI, doc reconciliation. `S09b`: acyclic release DAG (`G1–G8`), pinned static `libsystemd` + LGPL-2.1 §6, Gentoo/glibc+Qt6 OpenRC VM (`G6`), bidirectional RPM/DEB VM (`G5`), private Windows Release bundle (`G7`). |
| NEXT-S10 | `S10` | **Planned (after `S09a`)** | Passive non-activating D-Bus probing, non-mutating snapshot listing, 7-state `Evidence<T>` & `doctor` v2, `EnumerationSnapshot` consumer safety, non-blocking UI PAL paths, and factual DKMS/sig_enforce states. |
| NEXT-S11 | `S11` | **Planned (after `S10`)** | `pal::IPrivateFileStore`, `pal::ICrypto` (OpenSSL `libcrypto` / Windows CNG), rollback-safe `*.v2.obs` store hardening, source-driven `report` v2 redaction, and `history list` v2. |
| NEXT-S12 | `S12` | **Planned (after `S11`)** | Conservation-safe hardware history diff engine (`v2`), Linux serial provenance (`DeviceKey`/`stableId` frozen), Windows CfgMgr32 `VID/PID`/`UNIQUEID`/PCIe extraction, exit codes, and `p95 <= 1.10x` benchmark (`G8`). |

### A — Key v1.0 differentiators (pick subset after S)

* ⭐ **Type & physical connection tree views** (`A01`) — **Done**: cross-platform type vocabulary (`DeviceCategory`), physical parent/child Connection tree with ancestor preservation on filter and sysfs prefix fallback across GUI, TUI, and CLI (`--view type|connection`).
* ⭐ **Offline diagnostic reports with redaction** (`A02`) — **Implemented (hardening pending in `S11`)**: pure redaction & report generator (`core/diagnostic_report.hpp`) + `devmgr report [--format markdown|json] [--output <path>] [--no-redact]`. Source-driven redaction independent of `Device::serial`, atomic `-o` writes, passive daemon parity, and planned v2 schema remain in `NEXT-S11`.
* ⭐ **Cross-boot hardware history & comparison** (`A03`) — **Implemented (hardening pending in `S11–S12`)**: unprivileged hardware observation store (`core/hardware_history.hpp`, separate from `/var/lib/devmgrd/snapshots/`) + `devmgr history capture|list|diff`. Private-store hardening, `.v2.obs` rollback isolation, HMAC local fingerprints, and conservation-safe diffing remain in `NEXT-S11`/`NEXT-S12`.
* ⭐ **Identify available, unbound, or broken drivers** (`A08`) — **Done**: complements S05 (`diag-hardware`) with `devmgr devices drivers [--issues-only] [--json]` and `devmgr doctor` unbound-module summary.
* ⭐ **Expanded read-only CLI** (`A12`) — **Done**: `devmgr modules list|show`, `devmgr updates list`, `devmgr report`, `devmgr history`, `devmgr devices drivers`, and `devmgr doctor` with stable exit codes and JSON output.
* **Optional passive hardware readers** (`A04`–`A07`) — Deferred post-v1.0: SMART/NVMe health (no wake/selftests), `hwmon` (sensors), USB4/Thunderbolt/Type-C, and power/wakeup/rfkill read-only state.

### B — Target for v1.1

* Deep CPU/GPU/NPU info, monitors/EDID, audio/camera/input read-only, network/Bluetooth read-only, battery/charger, reversible `devmgr-*` modprobe options/blacklist rules, declarative diagnostic plugins, and additional distros/architectures (Arch/Nix/Gentoo, ARM64).

### C — Later (post-1.1)

* Read-only Web UI, Windows write-path/driver administration, macOS (`IOKit`) read-only support, multi-host inventory comparison, and advanced firmware/update workflows.

### D — Out of scope (do not add to 1.x)

* Overclocking/undervolting, BIOS/EC/fan/UEFI/firmware manipulation, indiscriminate auto-repair / "fix all" scripts, and remote privileged daemon control.

---

## Open Decisions Noted for Later

1. **Windows 1.0 launch tier:** Whether v1.0 ships Windows as stable read-only (requiring signed release assets and native acceptance) or as preview while Linux ships 1.0 stable.
2. **S vs A cut line for v1.0:** Whether all 8 S items gate 1.0 or whether new diagnostic subsystems (PCIe/IOMMU, `/dev/kmsg`) ship incrementally in 1.0.x once safety/integrity gates (S01–S03, S08) close.
3. **Seam boundaries:** Keeping S05 (`diag-hardware`) and A08 (driver candidate/unbound diagnostics) unified instead of splitting artificially; defining the exact boundary between S07 (rescue CLI) and A12 (expanded read CLI).
4. **Failure-mode policy:** Behavior of `critical_device_guard` when criticality evidence is incomplete (fail-closed vs warn-and-allow) and preserving `state.json` / snapshot device identity compatibility across S04 topology/dedup changes.

---

## Execution Order

1. ~~**S01** — Close and verify `gui-tui-native-polish`~~ (committed in `6ff079e`)
2. ~~**S02** — Crash-safe snapshot restore (`B20`, recovery slice 2)~~ (committed in `42dd0d4`)
3. ~~**S03** — Post-write real-state verification & critical device guards~~ (committed in `8944095`)
4. ~~**S05 (`diag-hardware`) + Windows problem codes**~~ — read-only PCIe/IOMMU/driver/CM_PROB diagnostics
5. ~~**S06 (`diag-kmsg`)**~~ — device-correlated `/dev/kmsg` logs + ApiVersion 5 `ReadDeviceLogs` + on-demand GUI/TUI/CLI surfaces
6. ~~**S04**~~ — Canonical topology, dedup & hotplug hardening
7. ~~**S07**~~ — Diagnostic/rescue CLI (`doctor`, capabilities, offline inventory parity)
8. **S08** — Packaging, signing, compatibility & upgrade contracts (automated contracts done; real `G1–G8` release qualification pending in `NEXT-S09` / `S09b`)
9. Selected **Tier A** differentiators (`A01`, `A08`, `A12` done; `A02`, `A03` implemented with hardening pending in `S11–S12`)
10. **v1.0 Closure (`NEXT-S09..S12`):** `S09a` -> `S10` -> `S11` -> `S12` -> `S09b` (`S09b` gated on `OQ-1` + `G1–G8`)
