#!/usr/bin/env bash
# Self-test for scripts/assert-absent-targets.sh covering:
#   1. Clean target list -> exit 0, multi-step script continues.
#   2. Planted forbidden target -> exit 1, multi-step bash -euo pipefail aborts.
#   3. Ninja failure (non-zero exit with empty stdout) -> non-zero exit, aborts.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
HELPER="$REPO_ROOT/scripts/assert-absent-targets.sh"
FORBIDDEN_SDBUS='^(devmgrd|devmgr_ipc_tests|devmgr_fwupd_tests|devmgr_fake_fwupd|devmgr_fwupd_smoke):'
FORBIDDEN_PNONE='^(devmgr_integration_tests|devmgr_pal_linux):'

tmp_dir="$(mktemp -d)"
trap 'rm -rf "$tmp_dir"' EXIT

cat > "$tmp_dir/ninja-clean" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' \
  'devmgr_core: STATIC_LIBRARY_LINKER__devmgr_core_Debug' \
  'devmgr_app: STATIC_LIBRARY_LINKER__devmgr_app_Debug' \
  'devmgr_tests: CXX_EXECUTABLE_LINKER__devmgr_tests_Debug'
EOF

cat > "$tmp_dir/ninja-planted-sdbus" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' \
  'devmgr_core: STATIC_LIBRARY_LINKER__devmgr_core_Debug' \
  'devmgrd: CXX_EXECUTABLE_LINKER__devmgrd_Debug' \
  'devmgr_tests: CXX_EXECUTABLE_LINKER__devmgr_tests_Debug'
EOF

cat > "$tmp_dir/ninja-planted-pnone" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' \
  'devmgr_core: STATIC_LIBRARY_LINKER__devmgr_core_Debug' \
  'devmgr_integration_tests: CXX_EXECUTABLE_LINKER__devmgr_integration_tests_Debug'
EOF

cat > "$tmp_dir/ninja-fail" <<'EOF'
#!/usr/bin/env bash
echo "ninja: error: loading 'build.ninja': No such file or directory" >&2
exit 2
EOF

chmod +x "$tmp_dir"/ninja-*

# Control 1: clean list -> complete multi-step script must exit 0 and reach AFTER_CHECK.
out1=""
rc1=0
out1="$(bash -euo pipefail -c '
    DEVMGR_NINJA_BIN="$1" bash "$2" "$3" "$4"
    echo "AFTER_CHECK"
' _ "$tmp_dir/ninja-clean" "$HELPER" "$tmp_dir" "$FORBIDDEN_SDBUS" 2>&1)" || rc1=$?
if [ "$rc1" -ne 0 ] || ! printf '%s\n' "$out1" | grep -qx 'AFTER_CHECK'; then
    echo "FAIL Control 1 (clean list): rc=$rc1 out=$out1" >&2
    exit 1
fi

# Control 2a: planted devmgrd -> multi-step script must exit 1 and NOT reach AFTER_CHECK.
out2a=""
rc2a=0
out2a="$(bash -euo pipefail -c '
    DEVMGR_NINJA_BIN="$1" bash "$2" "$3" "$4"
    echo "AFTER_CHECK"
' _ "$tmp_dir/ninja-planted-sdbus" "$HELPER" "$tmp_dir" "$FORBIDDEN_SDBUS" 2>&1)" || rc2a=$?
if [ "$rc2a" -ne 1 ] || printf '%s\n' "$out2a" | grep -qx 'AFTER_CHECK' \
   || ! printf '%s\n' "$out2a" | grep -q 'devmgrd:'; then
    echo "FAIL Control 2a (planted devmgrd): rc=$rc2a out=$out2a" >&2
    exit 1
fi

# Control 2b: planted devmgr_integration_tests -> multi-step script must exit 1 and NOT reach AFTER_CHECK.
out2b=""
rc2b=0
out2b="$(bash -euo pipefail -c '
    DEVMGR_NINJA_BIN="$1" bash "$2" "$3" "$4"
    echo "AFTER_CHECK"
' _ "$tmp_dir/ninja-planted-pnone" "$HELPER" "$tmp_dir" "$FORBIDDEN_PNONE" 2>&1)" || rc2b=$?
if [ "$rc2b" -ne 1 ] || printf '%s\n' "$out2b" | grep -qx 'AFTER_CHECK' \
   || ! printf '%s\n' "$out2b" | grep -q 'devmgr_integration_tests:'; then
    echo "FAIL Control 2b (planted devmgr_integration_tests): rc=$rc2b out=$out2b" >&2
    exit 1
fi

# Control 3: failing Ninja (exit 2, empty stdout) -> multi-step script must fail non-zero and NOT reach AFTER_CHECK.
out3=""
rc3=0
out3="$(bash -euo pipefail -c '
    DEVMGR_NINJA_BIN="$1" bash "$2" "$3" "$4"
    echo "AFTER_CHECK"
' _ "$tmp_dir/ninja-fail" "$HELPER" "$tmp_dir" "$FORBIDDEN_SDBUS" 2>&1)" || rc3=$?
if [ "$rc3" -eq 0 ] || printf '%s\n' "$out3" | grep -qx 'AFTER_CHECK'; then
    echo "FAIL Control 3 (failing ninja): rc=$rc3 out=$out3" >&2
    exit 1
fi

echo "PASS: assert-absent-targets controls (clean=0, planted-sdbus=1, planted-pnone=1, ninja-fail=$rc3)"
