# Platform Support, Packaging & Upgrade Policy (v1.0)

This document defines the supported platforms, shipped artifacts, signing/provenance
verification, init-system coverage, and upgrade/downgrade policy for Cross-Device
Manager v1.0.

## 1. Platform Support Tiers

| Platform | Tier | Shipped Binaries | Capabilities |
|---|---|---|---|
| **Linux x86_64 (systemd)** — Ubuntu 22.04/24.04+, Debian 12+, Fedora 40+ | **Tier 1 (Stable v1.0 target, subject to `G1–G5`/`G8`)** | `devmgr-gui`, `devmgr-tui`, `devmgr`, `devmgrd` | Full read/write management, D-Bus ApiVersion 5, Polkit, snapshots, fwupd/DKMS, `/dev/kmsg` |
| **Linux x86_64 (OpenRC / generic tarball)** — Gentoo (glibc + Qt6) | **Tier 1 v1.0 target (subject to `G6`; pre-tag Tier 2 fallback if `G6` fails)** | `devmgr-gui`, `devmgr-tui`, `devmgr`, `devmgrd` | Full read/write via `packaging/install.sh` + `packaging/devmgrd.initd` + D-Bus activation. **Alpine / musl is unsupported** until a dedicated native musl build and test suite exists. |
| **Windows x86_64** — Windows 10 v1607+ (CLI/backend), Windows 10 v1809+ / Windows 11 (GUI) | **Read-Only Preview (v1.0; not published as release asset)** | `devmgr` (1607+), `devmgr-gui` (1809+) | Read-only device inventory, PCIe link & `CM_PROB_*` diagnostics, `devmgr doctor`, `devmgr report`, `devmgr history`. No privileged mutations, no daemon, no `/dev/kmsg`. Below 1607 is unsupported; 1607–1803 is CLI-only. |

## 2. Shipped Artifacts & Verification

Every tagged Linux release (`v*`) cut by `.github/workflows/release.yml` produces:

- `devmgr-<version>-linux-x86_64.deb` (Ubuntu 22.04 glibc baseline, forward-compatible with 24.04+)
- `devmgr-<version>-linux-x86_64.rpm` (Fedora, verified with `rpm -V` in `rpm-verify` job)
- `devmgr-<version>-linux-x86_64.tar.gz` (generic Linux tarball with `packaging/install.sh`, `uninstall.sh`, `devmgrd.service`, `devmgrd.initd`)
- `SBOM.spdx.json` (Syft SPDX merged with static/vendored overlay via `packaging/sbom/merge-sbom.py`)
- `SHA256SUMS` covering all release artifacts
- Detached `minisign` signatures (`*.minisig`) verified against `packaging/signing/devmgr.pub`
- GitHub Build Provenance Attestation (`actions/attest-build-provenance@v2`)

### Pre-Release Owner Gate (`G1–G8`, full qualification tracked in `S09b`)

Before publishing a non-draft v1.0 tag (note: automated contract guards in `S08` are complete, while end-to-end `G1–G8` qualification remains pending `S09b`):
1. Confirm `packaging/signing/devmgr.pub` (committed key ID `8AFE327527D603BC`) matches the configured `MINISIGN_SECRET_KEY` / `MINISIGN_PASSWORD` secrets (per `packaging/signing/README.md`).
2. Confirm automated `G1–G3` jobs (Linux debug/nosdbus/platform-none, `clang-tidy`, RPM verification, extracted-ELF reproducibility) pass on the exact candidate tag commit.
3. Run the disposable VM gates on the exact Stage 1a candidate artifacts:
   - `test/vm/phase8-sandbox-smoke.sh <usb-syspath>` (verifies `ProtectSystem=strict`, `CAP_SYS_MODULE`, `CAP_SYSLOG`, `/dev/kmsg`, `devmgr doctor`, and zero sandbox denials)
   - `test/vm/upgrade-matrix.sh` (`G5`: fresh install, bidirectional upgrade/downgrade with live daemon replacement, and interrupted-install recovery)
   - Gentoo/glibc+Qt6 OpenRC VM smoke (`G6`: clean install, paired OpenRC upgrade/downgrade, interrupted-install recovery, exclusive `devmgrd` ownership; if `G6` fails, demote OpenRC to Tier 2 before cutting the final tag)
4. Run Windows CI build/test matrix (`windows-debug` + GUI + CLI/GUI smoke) and mandatory native Windows Read-Only Preview smoke (`G7`, never published as a release asset), plus performance gate (`G8`).

## 3. Compatibility & Upgrade Guarantees

- **D-Bus API Compatibility:** `devmgrd` exposes `ApiVersion` (currently `5`). Older clients calling v1–v4 verbs continue to work; newer clients check `ensureApi(5)` before calling `ReadDeviceLogs` and report a calm upgrade/restart error if talking to an older daemon.
- **Persistent State & Snapshots:** `/var/lib/devmgrd/state.json` and `/var/lib/devmgrd/snapshots/*.json` are preserved across package upgrades and removals (deleted only on explicit purge). Device `stableId` hashes remain backward-compatible across S04 topology/deduplication updates.
- **Interrupted Install Recovery:** Both `packaging/deb/postinst` and `packaging/rpm/post` are strictly idempotent and never force-start `devmgrd`; bus activation brings up the daemon cleanly once configuration finishes.
- **Automated Contract Guard:** `scripts/verify-packaging-contracts.sh` runs in CTest (`packaging_contract_guard`) on every Linux build to enforce systemd directives, Polkit XML validity, scriptlet syntax, SBOM schema validity, and release workflow gates.
