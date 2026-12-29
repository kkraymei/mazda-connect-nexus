#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Combined stick: start the gauge trial (gauge.sh, the gauge stick's own
# tweaks.sh) once the HUD read-only check has reached its recording phase.
#
# Why wait: the HUD check waits for the unit to finish starting, then surveys
# the stock GUI (uiprobe.sh hashes the fuel monitor files the gauge would
# bind-mount over) and shows notes through jci-dialog, killing any other
# dialog first, which would hide the gauge's READY note. Once recording has
# started (a new logs/*/signals folder), the HUD side only shows a one-second
# "Saved part N" note every few minutes.
#
# Waits at most COMBO_WAIT_MAX seconds (default 300), then starts anyway, except on a stick that
# can install (cphud-au/auto_action): there it waits only for recording, which an install run
# never reaches (it restarts the unit; after the restart the same stick checks and records).
# Stops without starting when the stick is pulled. The gauge's start.sh refuses a stick with
# auto_action unless CPHUD_COMBO_AFTER_HUD=1 says it was started here, after recording began.
cd "$(dirname "$0")" || exit 1
max=${COMBO_WAIT_MAX:-300}
poll=${COMBO_POLL:-2}
[ -r ./cphud-combo ] && [ -r ./gauge.sh ] && [ -r ./cphud-gauge-trial/TRIAL ] || exit 0
[ -e ./cphud-au/auto_action ] && max=-1
old=" ${COMBO_OLD-$(echo cphud-au/logs/*/)} "
CPHUD_COMBO_AFTER_HUD=1; export CPHUD_COMBO_AFTER_HUD
waited=0
while [ "$max" -lt 0 ] || [ "$waited" -lt "$max" ]; do
    # recording started (logs/*/signals), or a check without recording is over (logs/*/check-done)
    for s in cphud-au/logs/*/signals cphud-au/logs/*/check-done; do
        [ -e "$s" ] || continue
        d=${s%signals}; d=${d%check-done}
        case "$old" in *" $d "*) continue ;; esac
        exec sh ./gauge.sh
    done
    [ -r ./cphud-gauge-trial/TRIAL ] || exit 0
    sleep "$poll"
    waited=$((waited + poll))
done
[ -r ./cphud-gauge-trial/TRIAL ] || exit 0
exec sh ./gauge.sh
