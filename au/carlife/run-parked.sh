#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Run the CarLife trial from an existing local CMU shell.
set -eu

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ] || { [ "$#" -eq 3 ] && [ "$3" != "--capture" ]; }; then
    echo "usage: sh run-parked.sh USB-PORT LOG-DIRECTORY [--capture]" >&2
    exit 2
fi
port=$1
source_dir=$(cd "$(dirname "$0")" && pwd -P)
logs=$(cd "$2" && pwd -P)
if pidof hicar-probe >/dev/null 2>&1; then
    echo "HiCar is active. Disconnect the HiCar phone before starting CarLife." >&2
    exit 1
fi
work=/tmp/cphud-carlife-parked
if ! mkdir -m 700 "$work"; then
    echo "CarLife is already running or $work is still in use" >&2
    exit 1
fi
probe_pid=
cleanup() {
    if [ -n "$probe_pid" ]; then
        kill "$probe_pid" 2>/dev/null || :
        wait "$probe_pid" 2>/dev/null || :
    fi
    rm -f "$work/carlife-probe" "$work/hicar-view"
    rmdir "$work"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

cp "$source_dir/carlife-probe" "$source_dir/hicar-view" "$work/"
chmod 700 "$work/carlife-probe" "$work/hicar-view"
run=$(mktemp -d "$logs/run-XXXXXX")
echo "CarLife log directory: $run"
record=${3:-}
set -- --usb "$port" --seconds 90 --idle-timeout 15 --watch-path "$run" \
    --viewer "$work/hicar-view" --input /dev/input/filtered-keyboard0 --volume-popup --hud \
    --music-player "$work/hicar-view" --prompt-player "$work/hicar-view" --mic-device mic
if [ "$record" = "--capture" ]; then set -- "$@" --capture "$run/video.hvf"; fi
"$work/carlife-probe" "$@" 2>"$run/probe.log" &
probe_pid=$!
status=0
wait "$probe_pid" || status=$?
probe_pid=
if [ -d "$run" ]; then
    grep '^RESULT ' "$run/probe.log" > "$run/result.txt" || :
    cat "$run/result.txt"
fi
exit "$status"
