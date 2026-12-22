#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# USB entry point. Started by ./t when the CMU's update scanner sees the
# stick (jci-autoupdate + the two .up trigger files, CVE-2024-8359). Shows a
# menu on the centre display and hands the chosen action to cphud-au/run.sh.
# Does not start sshd and does not change any password.
D=$(dirname "$(readlink -f "$0" 2>/dev/null || echo "$0")")
RUN="$D/cphud-au/run.sh"
DLG=/jci/tools/jci-dialog
TITLE="CarPlay HUD (AU)"

hwclock --hctosys 2>/dev/null

# The watchdog is switched off only while a question dialog waits for a tap,
# and put back to its previous value straight after. The automatic read-only
# check (which can record for a whole drive) never touches it.
WD="/sys/class/gpio/Watchdog Disable/value"
WD_OLD=""
wd_off()     { WD_OLD=$(cat "$WD" 2>/dev/null); echo 1 > "$WD" 2>/dev/null; }
wd_restore() { [ -n "$WD_OLD" ] && echo "$WD_OLD" > "$WD" 2>/dev/null; WD_OLD=""; }

if [ ! -f "$RUN" ]; then
    $DLG --info --title="$TITLE" --text="ERROR: cphud-au folder missing on the USB stick." --no-cancel &
    sleep 15; killall -q jci-dialog; exit 1
fi

AUTO=$(tr -cd 'a-z' 2>/dev/null < "$D/cphud-au/auto_action")
if [ "$AUTO" = install ] || [ "$AUTO" = uninstall ]; then
    # No-tap stick (for units whose touch and commander cannot reach a dialog):
    # run.sh counts down (pulling the stick cancels), then installs / removes and
    # restarts. Once there is nothing left to do it only runs the read-only check,
    # so leaving the stick in does not repeat anything.
    sh "$RUN" "auto-$AUTO"
elif [ ! -f "$D/cphud-au/libpatch-blmjcicarplay.so" ]; then
    # Probe-only stick: no shim on it and nothing it can change, so it runs the
    # read-only check by itself, without a tap (for units whose touch or
    # commander cannot reach the dialog). run.sh only shows timed info notes.
    sh "$RUN" probe
elif grep -q /data_persist/cphud-au/ /jci/sm/sm.conf /jci/sm/sm_WCP.conf 2>/dev/null; then
    wd_off
    $DLG --question --title="$TITLE" \
        --text="The CarPlay HUD patch is installed.\nWhat would you like to do?" \
        --ok-label="Check" --cancel-label="Remove"
    if [ $? -eq 0 ]; then
        wd_restore; sh "$RUN" probe
    else
        $DLG --question --title="$TITLE" --text="Remove the patch and restart the unit?" \
            --ok-label="Remove" --cancel-label="Cancel"
        ans=$?; wd_restore
        [ "$ans" -eq 0 ] && sh "$RUN" uninstall
    fi
else
    wd_off
    $DLG --question --title="$TITLE" \
        --text="Step 1: read-only check (changes nothing).\nStep 2: install.\n\nRun the check now?" \
        --ok-label="Check" --cancel-label="Install..."
    if [ $? -eq 0 ]; then
        wd_restore; sh "$RUN" probe
    else
        $DLG --question --title="$TITLE" \
            --text="Install the CarPlay HUD patch?\nThe unit restarts when done." \
            --ok-label="Install" --cancel-label="Cancel"
        ans=$?; wd_restore
        [ "$ans" -eq 0 ] && sh "$RUN" install
    fi
fi
wd_restore
killall -q jci-dialog 2>/dev/null
exit 0
