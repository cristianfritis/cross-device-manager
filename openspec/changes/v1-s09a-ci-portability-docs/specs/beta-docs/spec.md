## ADDED Requirements

### Requirement: Support, compatibility, backlog, and signing docs match repository HEAD
Repository policy and planning documentation (`docs/BACKLOG.md`, `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, and `packaging/signing/README.md`) SHALL accurately reflect the repository's actual state and declared v1.0 targets:
- `docs/BACKLOG.md` SHALL distinguish `S08` (automated packaging/contract guards done; real `G1–G8` release qualification pending in `S09b`), mark `A02` and `A03` as implemented with hardening pending in `S10–S12`, and align `NEXT-S09` through `NEXT-S12` with the five-slice closure sequence (`S09a -> S10 -> S11 -> S12 -> S09b`).
- `docs/PLATFORM-SUPPORT.md` SHALL state Linux systemd and Gentoo/glibc+Qt6 OpenRC (subject to `G6`, with pre-tag Tier 2 fallback) as v1.0 targets, SHALL NOT claim Alpine/musl support without a native musl build and test suite, and SHALL state Windows 10 1607 (CLI/backend) and 1809 (GUI) Read-Only Preview floors.
- `docs/COMPATIBILITY-POLICY.md` SHALL document D-Bus `ApiVersion 5` (`ReadDeviceLogs`) and document the versioning policy for unprivileged CLI JSON and local hardware history schemas, explicitly marking v2 schemas as **planned** rather than existing HEAD behavior.
- `packaging/signing/README.md` SHALL match the committed public key `packaging/signing/devmgr.pub` (`8AFE327527D603BC`) and remove any conflicting statement that no key is committed.

#### Scenario: Documentation audit finds zero factual drift against HEAD
- **WHEN** `docs/BACKLOG.md`, `docs/PLATFORM-SUPPORT.md`, `docs/COMPATIBILITY-POLICY.md`, and `packaging/signing/README.md` are cross-checked against `dbus_contract.hpp`, `packaging/signing/devmgr.pub`, and `CMakeLists.txt`
- **THEN** D-Bus `ApiVersion 5`, key ID `8AFE327527D603BC`, Windows 1607/1809 floors, Gentoo/glibc+Qt6 OpenRC scope (without Alpine/musl claims), `S08` (contracts done vs `G1–G8` qualification pending), `A02`/`A03` (implemented, hardening pending), `NEXT-S09..S12`, and planned-only v2 schema status match without contradiction
