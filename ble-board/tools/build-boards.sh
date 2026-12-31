#!/usr/bin/env bash
# Build the BLE board firmware for one or more boards.
#
#   tools/build-boards.sh                 every file in boards/
#   tools/build-boards.sh esp32-mcp2515   only the named builds
#
# Each build has its own directory and sdkconfig: build/<build-id>/. The app
# image goes to build/out/scrl-<build-id>.bin (BLE update), and the full flash
# image (bootloader, partition table, otadata, app at offset 0) to
# build/out/scrl-<build-id>-full.bin (first flash over USB).
#
# Up to 4 boards build at the same time. IDF_PY_BUILD_JOBS=N caps the compile
# jobs of all of them together (default: one per CPU).
#
# Needs ESP-IDF v5.5 in the environment (. $IDF_PATH/export.sh).
set -euo pipefail

cd "$(dirname "$0")/.."
command -v idf.py >/dev/null || { echo "idf.py not found: run . \$IDF_PATH/export.sh first" >&2; exit 1; }

if [ $# -eq 0 ]; then
    set -- $(ls boards/*.defaults | xargs -n1 basename | sed 's/\.defaults$//')
fi

mkdir -p build/out
fails=$(mktemp)
trap 'rm -f "$fails"' EXIT

build_one() {
    local id=$1 defaults="boards/$1.defaults" dir="build/$1" target size
    [ -f "$defaults" ] || { echo "no $defaults" >&2; echo "$id" >>"$fails"; return; }
    target=$(sed -n 's/^CONFIG_IDF_TARGET="\(.*\)"/\1/p' "$defaults")
    echo "=== $id ($target)"
    if idf.py -B "$dir" -D IDF_TARGET="$target" -D SDKCONFIG="$dir/sdkconfig" \
            -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;$defaults" build >"$dir.log" 2>&1 &&
        cp "$dir/scrl-ble-board.bin" "build/out/scrl-$id.bin" &&
        (cd "$dir" && esptool.py --chip "$target" merge_bin -o "../out/scrl-$id-full.bin" \
            @flash_args >/dev/null); then
        size=$(stat -c %s "build/out/scrl-$id.bin")
        echo "    ok: build/out/scrl-$id.bin ($size bytes)"
    else
        echo "    FAILED: see $dir.log" >&2
        echo "$id" >>"$fails"
    fi
}
export -f build_one
export fails

# Most of a rebuild is one-CPU work (CMake, link, image), so boards side by
# side save more time than more compile jobs for one board.
jobs=${IDF_PY_BUILD_JOBS:-$(nproc)}
boards=4
[ "$boards" -le "$#" ] || boards=$#
[ "$boards" -le "$jobs" ] || boards=$jobs
if [ "$boards" -gt 1 ]; then
    export IDF_PY_BUILD_JOBS=$((jobs / boards))
fi
printf '%s\0' "$@" | xargs -0 -n 1 -P "$boards" bash -c 'build_one "$1"' _

if [ -s "$fails" ]; then
    echo "failed: $(paste -sd ' ' "$fails")" >&2
    exit 1
fi
