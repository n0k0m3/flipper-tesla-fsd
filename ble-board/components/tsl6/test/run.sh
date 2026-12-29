#!/bin/sh
# Build the TSL6 engine for the host (32-bit) and replay a capture.
#   test/run.sh CAPTURE.log[.gz] [HEX56 | ble | remote]
# JOBS=N sets the number of parallel jobs (default: one per CPU).
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
JOBS=${JOBS:-$(nproc)}
export JOBS
# One directory per run: two checkouts can run this at the same time.
out=$(mktemp -d "${TMPDIR:-/tmp}/tsl6-replay.XXXXXX")
trap 'rm -rf "$out"' EXIT
trap 'exit 1' HUP INT TERM
# shellcheck disable=SC2016  # the inner shell expands $1 to $3
printf '%s\0' "$here"/vendor/m*/*.c "$here"/port/*.c "$here"/gen/*.c "$here"/test/replay.c |
    xargs -0 -n 1 -P "$JOBS" sh -c '
        mod=$(dirname "$3")
        exec gcc -m32 -O1 -g -fsigned-char -fno-strict-aliasing -w -fsanitize=address,undefined \
            -I"$1/vendor/include" -I"$1/port" -I"$mod" -c "$3" -o "$2/$(basename "$mod")_$(basename "$3").o"
    ' sh "$here" "$out"
gcc -m32 -c "$here/gen/ram_regions.S" -o "$out/ram_regions.o"
gcc -m32 -fsanitize=address,undefined -o "$out/replay" "$out"/*.o
cap=$1
shift
case "$cap" in
*.gz) gzip -dc "$cap" > "$out/capture.log"; cap=$out/capture.log ;;
esac
"$out/replay" "$cap" "$@"
