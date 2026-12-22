#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
cd "$(dirname "$0")" || exit 1
root=$(pwd -P)
# Starts as soon as the stick is seen (the user asked for no start-up wait,
# 2026-11-15). USB media may be mounted read-only: remount only this stick's
# own vfat mount, never a parent or a non-USB filesystem.
[ -r ./cphud-gauge-trial/TRIAL ] || exit 0
mnt=$(awk -v d="$root" '$2==d && $1 ~ /^\/dev\/sd[a-d]1$/ && $3=="vfat" {print $2; exit}' /proc/mounts)
if [ -n "$mnt" ]; then
    mount -o remount,rw "$mnt" 2>/dev/null || :
fi
log="$root/cphud-gauge-trial/trial.log"
if ( : >> "$log" ) 2>/dev/null; then
    export CPHUD_GAUGE_TRACE=1
    {
        printf '\n=== gauge USB entry: %s ===\n' "$(date)"
        printf 'mount=%s uptime=%s\n' "$root" "$(cut -d' ' -f1 /proc/uptime)"
        sh ./cphud-gauge-trial/start.sh
        result=$?
        printf 'gauge exit=%s\n' "$result"
        sync
        exit "$result"
    } >> "$log" 2>&1
else
    exec sh ./cphud-gauge-trial/start.sh
fi
