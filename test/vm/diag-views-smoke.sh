#!/usr/bin/env bash
# Read-only guest smoke test for diag-views (Driver view & expanded search).
#
# Run from the repository source root INSIDE the disposable Linux guest as an
# ordinary user after building build/linux-debug/cli/devmgr:
#
#   bash test/vm/diag-views-smoke.sh
#
# Expects the QEMU USB-storage spare device documented in test/vm/Vagrantfile
# (qemu-xhci at PCI addr=0x8, usb-storage on xhci.0), readable /sys, loaded
# usb-storage driver, and jq. Never mutates sysfs, services, or disk images.
set -euo pipefail

CLI="build/linux-debug/cli/devmgr"

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

[ -x "$CLI" ] || fail "tested CLI binary not found or not executable at $CLI"
command -v jq >/dev/null 2>&1 || fail "jq is required in the guest"
[ -d /sys/bus/usb/devices ] && [ -r /sys/bus/usb/devices ] ||
    fail "/sys/bus/usb/devices is not readable"

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

read_uevent_key() {
    local dir="$1"
    local key="$2"
    [ -r "$dir/uevent" ] || return 0
    awk -F= -v k="$key" '$1 == k { print substr($0, length(k) + 2); exit }' "$dir/uevent"
}

read_sysfs_driver() {
    local dir="$1"
    if [ -L "$dir/driver" ]; then
        basename "$(readlink -f "$dir/driver")"
    fi
}

# 1. Discover the single (usb_device/usb -> usb_interface/usb-storage) pair
#    under the Vagrant-declared xHCI PCI function (slot 08.0), without assuming
#    a USB bus number.
declare -a FOUND_PARENTS=()
declare -a FOUND_CHILDREN=()
declare -A SEEN_CHILDREN=()

shopt -s nullglob
for entry in /sys/bus/usb/devices/*; do
    canon="$(readlink -f "$entry")" || continue
    [[ "$canon" =~ ^/sys/devices/pci[^/]+/[^/]+:08\.0/usb[0-9]+/ ]] || continue
    [ -z "${SEEN_CHILDREN[$canon]+x}" ] || continue

    devtype="$(read_uevent_key "$canon" DEVTYPE)"
    [ "$devtype" = "usb_interface" ] || continue

    driver="$(read_sysfs_driver "$canon")"
    [ "$driver" = "usb-storage" ] || continue

    parent_dir="$(dirname "$canon")"
    [[ "$parent_dir" =~ ^/sys/devices/pci[^/]+/[^/]+:08\.0/usb[0-9]+/ ]] || continue

    parent_type="$(read_uevent_key "$parent_dir" DEVTYPE)"
    [ "$parent_type" = "usb_device" ] || continue

    parent_driver="$(read_sysfs_driver "$parent_dir")"
    [ "$parent_driver" = "usb" ] || continue

    SEEN_CHILDREN[$canon]=1
    FOUND_PARENTS+=("$parent_dir")
    FOUND_CHILDREN+=("$canon")
done
shopt -u nullglob

if [ "${#FOUND_CHILDREN[@]}" -ne 1 ]; then
    fail "expected exactly 1 (usb_device/usb -> usb_interface/usb-storage) pair under PCI slot 08.0, found ${#FOUND_CHILDREN[@]}"
fi

PARENT_PATH="${FOUND_PARENTS[0]}"
CHILD_PATH="${FOUND_CHILDREN[0]}"

# 2. Extract the interface's actual sysfs modalias and derive both search filters.
[ -r "$CHILD_PATH/modalias" ] || fail "cannot read $CHILD_PATH/modalias"
RAW_MODALIAS="$(tr -d '\r\n' < "$CHILD_PATH/modalias")"
[[ "$RAW_MODALIAS" == usb:* ]] || fail "unexpected interface modalias '$RAW_MODALIAS' (expected usb:* prefix)"
MODALIAS_FILTER="${RAW_MODALIAS#usb:}"
[ -n "$MODALIAS_FILTER" ] || fail "empty modalias substring after stripping usb: prefix"
PATH_FILTER="$CHILD_PATH"

run_cli_clean() {
    local out_file="$1"
    local err_file="$2"
    shift 2
    if ! "$CLI" "$@" >"$out_file" 2>"$err_file"; then
        local err_msg
        err_msg="$(cat "$err_file")"
        fail "CLI command failed: $CLI $* (stderr: $err_msg)"
    fi
    if [ -s "$err_file" ]; then
        fail "unexpected stderr from '$CLI $*': $(cat "$err_file")"
    fi
}

# 3. Resolve parent/child IDs and canonical names from flat JSON before assertions.
FLAT_JSON="$TMPDIR/flat.json"
FLAT_ERR="$TMPDIR/flat.err"
run_cli_clean "$FLAT_JSON" "$FLAT_ERR" devices list --json

jq -e 'type == "array"' "$FLAT_JSON" >/dev/null || fail "flat JSON output is not an array"

parent_count="$(jq --arg p "$PARENT_PATH" '[.[] | select(.identity == $p)] | length' "$FLAT_JSON")"
child_count="$(jq --arg c "$CHILD_PATH" '[.[] | select(.identity == $c)] | length' "$FLAT_JSON")"
[ "$parent_count" -eq 1 ] || fail "expected 1 flat JSON record for parent '$PARENT_PATH', got $parent_count"
[ "$child_count" -eq 1 ] || fail "expected 1 flat JSON record for child '$CHILD_PATH', got $child_count"

PARENT_ID="$(jq -r --arg p "$PARENT_PATH" '.[] | select(.identity == $p) | .id // empty' "$FLAT_JSON")"
PARENT_NAME="$(jq -r --arg p "$PARENT_PATH" '.[] | select(.identity == $p) | .name // empty' "$FLAT_JSON")"
CHILD_ID="$(jq -r --arg c "$CHILD_PATH" '.[] | select(.identity == $c) | .id // empty' "$FLAT_JSON")"
CHILD_NAME="$(jq -r --arg c "$CHILD_PATH" '.[] | select(.identity == $c) | .name // empty' "$FLAT_JSON")"
CHILD_PARENT_ID="$(jq -r --arg c "$CHILD_PATH" '.[] | select(.identity == $c) | .parent // empty' "$FLAT_JSON")"
CHILD_DRIVER="$(jq -r --arg c "$CHILD_PATH" '.[] | select(.identity == $c) | .driver // empty' "$FLAT_JSON")"

[ -n "$PARENT_ID" ] || fail "missing parent id in flat JSON"
[ -n "$PARENT_NAME" ] || fail "missing parent name in flat JSON"
[ -n "$CHILD_ID" ] || fail "missing child id in flat JSON"
[ -n "$CHILD_NAME" ] || fail "missing child name in flat JSON"
[ "$CHILD_ID" != "$PARENT_ID" ] || fail "child and parent share the same id '$CHILD_ID'"
[ "$CHILD_PARENT_ID" = "$PARENT_ID" ] ||
    fail "child parent field '$CHILD_PARENT_ID' does not match parent id '$PARENT_ID'"
[ "$CHILD_DRIVER" = "usb-storage" ] ||
    fail "expected child driver 'usb-storage' in flat JSON, got '$CHILD_DRIVER'"

assert_driver_human() {
    local label="$1"
    local file="$2"

    local current_group=""
    local child_hits=0
    local child_line=""
    local line=""

    while IFS= read -r line || [ -n "$line" ]; do
        if [[ "$line" != "  "* ]]; then
            [ -n "$line" ] && current_group="$line"
            continue
        fi
        if [[ "$line" == *"  ${PARENT_ID}" ]]; then
            fail "$label: omitted USB parent row appeared by id '$PARENT_ID': $line"
        fi
        if [[ "$line" == *"  ${CHILD_ID}" ]]; then
            [ "$current_group" = "── usb-storage ──" ] ||
                fail "$label: child row '$CHILD_ID' appeared under group '$current_group', expected '── usb-storage ──'"
            child_hits=$((child_hits + 1))
            child_line="$line"
        fi
    done < "$file"

    [ "$child_hits" -eq 1 ] ||
        fail "$label: expected exactly 1 child row under usb-storage with id '$CHILD_ID', found $child_hits"

    local body="${child_line#  }"
    if [ "$CHILD_NAME" != "$PARENT_NAME" ]; then
        local expected_prefix="${CHILD_NAME} — ${PARENT_NAME}"
        case "$body" in
            "${expected_prefix}  ("*|"${expected_prefix}  ["*) ;;
            *)
                fail "$label: expected Driver parent suffix '${expected_prefix}' before identity/bus decoration, got: $child_line"
                ;;
        esac
    else
        case "$body" in
            "${CHILD_NAME} — "*)
                fail "$label: unexpected Driver parent suffix when child and parent share name '$CHILD_NAME': $child_line"
                ;;
            "${CHILD_NAME}  ("*|"${CHILD_NAME}  ["*) ;;
            *)
                fail "$label: unexpected child row shape for equal names '$CHILD_NAME': $child_line"
                ;;
        esac
    fi
}

assert_driver_json() {
    local label="$1"
    local file="$2"

    jq -e 'type == "array" and all(.[]; type == "object" and (.group | type == "string") and (.devices | type == "array"))' \
        "$file" >/dev/null || fail "$label: grouped JSON does not match [{group: string, devices: array}]"

    jq -e --arg child_path "$CHILD_PATH" --arg child_id "$CHILD_ID" \
        '([.[] | select(.group == "usb-storage") | .devices[] | select(.identity == $child_path and .id == $child_id)] | length) == 1' \
        "$file" >/dev/null || fail "$label: child identity '$CHILD_PATH' (id '$CHILD_ID') missing under usb-storage in grouped JSON"

    jq -e --arg parent_id "$PARENT_ID" \
        '([.[].devices[] | select(.id == $parent_id)] | length) == 0' \
        "$file" >/dev/null || fail "$label: parent id '$PARENT_ID' appeared as a device row in grouped JSON"
}

check_driver_case() {
    local tag="$1"
    shift
    local human_out="$TMPDIR/${tag}.txt"
    local human_err="$TMPDIR/${tag}.txt.err"
    local json_out="$TMPDIR/${tag}.json"
    local json_err="$TMPDIR/${tag}.json.err"

    run_cli_clean "$human_out" "$human_err" devices list --view driver "$@"
    assert_driver_human "$tag (human)" "$human_out"

    run_cli_clean "$json_out" "$json_err" devices list --view driver "$@" --json
    assert_driver_json "$tag (json)" "$json_out"
}

# 4. Verify unfiltered, modalias-filtered, and canonical-path-filtered Driver calls.
check_driver_case "unfiltered"
check_driver_case "modalias" --filter "$MODALIAS_FILTER"
check_driver_case "path" --filter "$PATH_FILTER"

echo "DIAG-VIEWS VM SMOKE OK"
