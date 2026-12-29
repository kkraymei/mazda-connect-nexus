#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
set -eu
cd "$(dirname "$0")"
# A failure, removal, or cleanup failure must not start the next trial.
[ -r ./cphud-sequence ] && [ -r ./cphud-gauge-trial/TRIAL ] || exit 1
sh ./cphud-flac-trial/start.sh --then-gauge
[ -r ./cphud-sequence ] && [ -r ./cphud-flac-trial/TRIAL ] &&
    [ -r ./cphud-gauge-trial/TRIAL ] && [ ! -e /tmp/cphud-flac-trial ] || exit 0
# [2026-11-15] Same gauge diagnostics as the gauge-only stick (cphud-gauge-trial/trial.log).
# The FLAC step has already remounted the stick read-write.
log=./cphud-gauge-trial/trial.log
if ( : >> "$log" ) 2>/dev/null; then
    export CPHUD_GAUGE_TRACE=1
    printf '\n=== gauge entry from the FLAC sequence: %s uptime=%s ===\n' \
        "$(date)" "$(cut -d' ' -f1 /proc/uptime)" >> "$log"
    exec sh ./cphud-gauge-trial/start.sh >> "$log" 2>&1
fi
exec sh ./cphud-gauge-trial/start.sh
