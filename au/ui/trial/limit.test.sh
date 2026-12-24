#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# start.sh's time limit (2026-12-24): no "minutes" file, empty or 0 = no limit; whole minutes otherwise;
# anything else counts as none. Runs the limit lines of start.sh itself.
#   sh product/au/ui/trial/limit.test.sh
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
code=$(sed -n '/^limit=0$/,/^limit=\$((limit \* 60))$/p' "$HERE/start.sh")
[ -n "$code" ] || { echo "FAIL: limit lines not found in start.sh"; exit 1; }
usb=$(mktemp -d); trap 'rm -rf "$usb"' EXIT
pass=0; fail=0
check() {  # check <file content or -> <want seconds>
    rm -f "$usb/minutes"; [ "$1" = - ] || printf '%s\n' "$1" > "$usb/minutes"
    got=$(usb=$usb; eval "$code"; echo "$limit")
    if [ "$got" = "$2" ]; then pass=$((pass + 1)); echo "  ok   minutes '$1' -> $2 s"
    else fail=$((fail + 1)); echo "  FAIL minutes '$1' -> $got s, want $2"; fi
}
check - 0; check '' 0; check 0 0; check 5 300; check 30 1800; check abc 0; check '-3' 0; check '2.5' 0
echo; echo "RESULT: $pass passed, $fail failed"; [ "$fail" -eq 0 ]
