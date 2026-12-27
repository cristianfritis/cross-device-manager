#!/usr/bin/env bash
# Automated packaging, sandbox, policy, and scriptlet contract guard (S08).
# Runs without root or VM during CTest and CI so regressions in unit hardening,
# Polkit actions, shell scriptlets, or SBOM metadata fail fast before release.
set -euo pipefail

ROOT=${1:-$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)}

fail() {
    echo "packaging-contract: FAIL: $*" >&2
    exit 1
}

# 1. Verify shell scriptlet syntax (Debian, RPM, tarball, OpenRC).
for script in \
    "$ROOT/packaging/install.sh" \
    "$ROOT/packaging/uninstall.sh" \
    "$ROOT/packaging/manifest.sh" \
    "$ROOT/packaging/deb/postinst" \
    "$ROOT/packaging/deb/prerm" \
    "$ROOT/packaging/deb/postrm" \
    "$ROOT/packaging/rpm/post" \
    "$ROOT/packaging/rpm/preun"; do
    [ -f "$script" ] || fail "missing packaging script: $script"
    sh -n "$script" || fail "syntax error in $script"
done

[ -f "$ROOT/packaging/devmgrd.initd" ] || fail "missing OpenRC init script"
grep -q 'command="/usr/local/bin/devmgrd"' "$ROOT/packaging/devmgrd.initd" \
    || fail "devmgrd.initd missing expected command path"
grep -q 'need dbus' "$ROOT/packaging/devmgrd.initd" \
    || fail "devmgrd.initd missing dbus dependency"

# 2. Verify systemd unit matches docs/PRIVILEGE-AUDIT.md (including S06 /dev/kmsg).
UNIT="$ROOT/daemon/data/devmgrd.service"
[ -f "$UNIT" ] || fail "missing $UNIT"
for directive in \
    "ProtectSystem=strict" \
    "ProtectHome=yes" \
    "PrivateTmp=yes" \
    "NoNewPrivileges=yes" \
    "ProtectKernelTunables=no" \
    "ProtectKernelModules=no" \
    "ProtectKernelLogs=no" \
    "BindReadOnlyPaths=/dev/kmsg" \
    "DeviceAllow=/dev/kmsg r" \
    "CapabilityBoundingSet=CAP_SYS_MODULE CAP_SYSLOG"; do
    grep -Fq "$directive" "$UNIT" || fail "devmgrd.service missing required directive: $directive"
done

# 3. Verify Polkit policy XML validity and all 5 required actions.
POLICY="$ROOT/daemon/data/org.devmgr.policy"
[ -f "$POLICY" ] || fail "missing $POLICY"
python3 - "$POLICY" <<'PY'
import sys, xml.etree.ElementTree as ET

tree = ET.parse(sys.argv[1])
root = tree.getroot()
actions = {a.attrib.get("id"): a for a in root.findall("action")}
required = {
    "org.devmgr.set-device-enabled",
    "org.devmgr.manage-modules",
    "org.devmgr.manage-drivers",
    "org.devmgr.manage-snapshots",
    "org.devmgr.read-kernel-log",
}
missing = required - set(actions)
if missing:
    sys.exit(f"missing polkit actions: {sorted(missing)}")

klog = actions["org.devmgr.read-kernel-log"].find("defaults")
if klog is None:
    sys.exit("read-kernel-log missing defaults")
if (klog.findtext("allow_any") or "").strip() != "no":
    sys.exit("read-kernel-log allow_any must be 'no'")
if (klog.findtext("allow_inactive") or "").strip() != "no":
    sys.exit("read-kernel-log allow_inactive must be 'no'")
if (klog.findtext("allow_active") or "").strip() != "auth_admin_keep":
    sys.exit("read-kernel-log allow_active must be 'auth_admin_keep'")
PY

# 4. Verify SBOM merge script and SPDX overlay JSON.
python3 -m py_compile "$ROOT/packaging/sbom/merge-sbom.py"
python3 -c 'import json, sys; json.load(open(sys.argv[1]))' "$ROOT/packaging/sbom/overlay.spdx.json"

# 5. Verify signing key file & release workflow gates exist.
[ -f "$ROOT/packaging/signing/devmgr.pub" ] || fail "missing packaging/signing/devmgr.pub"
[ -f "$ROOT/.github/workflows/release.yml" ] || fail "missing release.yml"
for gate in "rpm-verify:" "reproducibility:" "minisign" "attest-build-provenance" "SBOM.spdx.json"; do
    grep -Fq "$gate" "$ROOT/.github/workflows/release.yml" \
        || fail "release.yml missing required gate/artifact: $gate"
done

# 6. Verify upgrade/sandbox VM scripts have valid bash syntax.
for vmscript in \
    "$ROOT/test/vm/phase8-sandbox-smoke.sh" \
    "$ROOT/test/vm/deb-upgrade-smoke.sh" \
    "$ROOT/test/vm/upgrade-matrix.sh" \
    "$ROOT/test/vm/install-smoke.sh"; do
    [ -f "$vmscript" ] || fail "missing VM script: $vmscript"
    bash -n "$vmscript" || fail "bash syntax error in $vmscript"
done

echo "packaging-contract: OK"
