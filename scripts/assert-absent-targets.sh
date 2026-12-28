#!/usr/bin/env bash
# Assert that none of the Ninja targets in <build-dir> match <forbidden-regex>.
# Captures Ninja's target list first (requiring exit 0 under set -e) and exits 1
# explicitly if grep finds a match, avoiding the POSIX/bash errexit exemption on
# `! ninja ... | grep ...` pipelines.
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "usage: $0 <build-dir> <forbidden-target-regex>" >&2
    exit 2
fi

build_dir="$1"
forbidden_regex="$2"
ninja_bin="${DEVMGR_NINJA_BIN:-ninja}"

targets="$("$ninja_bin" -C "$build_dir" -t targets all)"

if matches="$(printf '%s\n' "$targets" | grep -E "$forbidden_regex")"; then
    echo "ERROR: forbidden target(s) present in '$build_dir':" >&2
    printf '%s\n' "$matches" >&2
    exit 1
fi
