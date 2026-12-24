#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Runs one action from the USB stick, logs everything to the stick and shows
# the result on the centre display.
#   run.sh probe      read-only report, no changes
#   run.sh install    probe snapshot, install, reboot
#   run.sh uninstall  uninstall, reboot
#   run.sh auto-install / auto-uninstall
#                     no-tap sticks (cphud-au/auto_action): count down, pull the
#                     stick to cancel, then install / uninstall and reboot. When
#                     there is nothing left to do (already installed / already
#                     removed, or an earlier automatic attempt failed) they only
#                     run the read-only check.
HERE=$(cd "$(dirname "$0")" && pwd -P)
. "$HERE/common.sh"
ACTION=${1:-probe}
DLG=$R/jci/tools/jci-dialog
TITLE="CarPlay HUD (AU)"
dlg_run() { "$DLG" "$@"; }         # the stock dialog, when dlg.sh is not on the stick
if [ -f "$HERE/dlg.sh" ]; then . "$HERE/dlg.sh"; dlg_setup "$HERE"; fi

# Notes stay short: what happened, what to do. Details go to the log.
say() {  # say <seconds> <text>
    if [ -n "$R" ]; then           # offline test: record the text, do not wait
        dlg_run --info --title="$TITLE" --text="$2" --no-cancel
        return
    fi
    killall -q jci-dialog 2>/dev/null
    dlg_run --info --title="$TITLE" --text="$2" --no-cancel &
    sleep "$1"
    killall -q jci-dialog 2>/dev/null
}

# Let the unit finish starting (and the engine start) before doing anything.
# Five checks that began right at power-on were cut off by a restart of the
# unit within the first minute; waiting keeps the check out of that window and
# shows whether such a restart has anything to do with the stick.
# cphud-au/start_delay = minimum unit uptime in seconds before a check (0 = none).
START_UP=$(cut -d' ' -f1 "$R/proc/uptime" 2>/dev/null)
WAITED=0
if [ "$ACTION" = probe ] || [ "$ACTION" = auto-install ] || [ "$ACTION" = auto-uninstall ]; then
    min=$(tr -cd '0-9' 2>/dev/null < "$HERE/start_delay"); min=${min:-60}
    up=${START_UP%%.*}; up=${up:-$min}
    if [ "$up" -lt "$min" ]; then
        WAITED=$((min - up))
        # [2026-12-14] The only start-up note: the "check started" note is skipped after this one.
        say 4 "Read-only check starts in $WAITED s."
        [ -z "$R" ] && [ "$WAITED" -gt 4 ] && sleep $((WAITED - 4))
    fi
fi

# Why the stick could not be used, kept in the car: with no writable stick there is nowhere else to
# put it (2026-12-22: an ERROR note, nothing on the stick, the cause never found). The newest
# FAIL_KEEP notes, about 30 KB each; the next check copies them to its log folder, an uninstall
# removes them. They stay in the car after a copy: a stick that failed once is no safe place.
# [2026-12-24] Copied once, not at every check: once a note reads back the same from the stick it moves
# to sent/ (the newest FAIL_KEEP kept, named after the log folder that took it). An uninstall copies
# sent/ too. Before, every check brought the same note back (12-23 17:40 note, in 081-087).
FAIL_DIR=$R/data_persist/cphud-fail
FAIL_KEEP=5
fail_note() {  # fail_note <what failed> <error text>; 0 = saved
    mkdir -p "$FAIL_DIR" 2>/dev/null || return 1
    k=$FAIL_KEEP
    while [ "$k" -gt 1 ]; do
        [ -f "$FAIL_DIR/fail-$((k - 1)).txt" ] && mv -f "$FAIL_DIR/fail-$((k - 1)).txt" "$FAIL_DIR/fail-$k.txt"
        k=$((k - 1))
    done
    f=$FAIL_DIR/fail-1.txt
    {
        echo "failed: $1"
        echo "error: ${2:-none given}"
        echo "action $ACTION, stick $(cat "$HERE/VERSION" 2>/dev/null), folder $HERE"
        echo "uptime $(cut -d' ' -f1 "$R/proc/uptime" 2>/dev/null) s (stick seen at ${START_UP:-?} s), $(date 2>/dev/null)"
        echo "mount point: ${STICK_MNT:-unknown}; remount read-write: ${MNT_RC:-not tried} ${MNT_ERR:-}"
        echo "== mounts"; grep -E '/mnt/|/media/|/dev/sd|data_persist' /proc/mounts 2>/dev/null
        echo "== kernel, disk and USB lines"
        ${CPHUD_DMESG:-dmesg} 2>/dev/null | grep -iE 'fat|sd[a-z]|usb|scsi|i/o error|read-only' | tail -n 80 | cut -c1-200
        echo "== kernel, last lines"; ${CPHUD_DMESG:-dmesg} 2>/dev/null | tail -n 80 | cut -c1-200
    } > "$f" 2>/dev/null
    [ -s "$f" ] || return 1
    # A failing stick can hang whoever reads it: this part must not hold up the note on the screen.
    {
        sync
        { echo "== space"; df -k "$HERE" 2>&1
          echo "== stick"; ls -la "$HERE/.." "$HERE" 2>&1 | head -n 80; } >> "$f"
        sync
    } < /dev/null > /dev/null 2>&1 &
    [ -z "$R" ] || wait "$!"       # offline test: no race with the checks
    return 0
}
fail_copy() {  # fail_copy <dest>: the notes of earlier failures not yet brought back, onto the stick
    k=0; tag=${1%/*}; tag=${tag##*/}
    for f in "$FAIL_DIR"/*.txt; do
        [ -f "$f" ] && mkdir -p "$1" && cp "$f" "$1/${f##*/}" 2>/dev/null && k=$((k + 1))
    done
    [ "$k" -eq 0 ] && [ "$ACTION" != uninstall ] && return 0
    sync
    for f in "$FAIL_DIR"/*.txt; do
        [ -f "$f" ] && cmp -s "$f" "$1/${f##*/}" 2>/dev/null &&
            mkdir -p "$FAIL_DIR/sent" && mv -f "$f" "$FAIL_DIR/sent/$tag-${f##*/}"
    done
    # Newest FAIL_KEEP in sent/: log folders sort by run number.
    ls "$FAIL_DIR/sent" 2>/dev/null | sort -r | tail -n +$((FAIL_KEEP + 1)) | while read -r f; do rm -f "$FAIL_DIR/sent/$f"; done
    if [ "$ACTION" = uninstall ]; then       # the uninstall removes them all: bring the sent ones too
        for f in "$FAIL_DIR"/sent/*.txt; do
            [ -f "$f" ] && mkdir -p "$1/sent" && cp "$f" "$1/sent/" 2>/dev/null
        done
    fi
    [ "$k" -eq 0 ] || echo "$k note(s) of earlier failures, copied once (kept in the car under sent/): $(basename "$1")/"
}

# The media player mounts the stick read-only. Remount the stick's own mount
# point (the longest /proc/mounts entry that contains this folder) read-write
# so the logs can be written. This touches only the stick, never the unit's
# file systems, and lasts until the stick is removed.
STICK_MNT=$(awk -v d="$HERE/" 'index(d, $2 "/") == 1 && length($2) > length(m) { m = $2 } END { print m }' /proc/mounts 2>/dev/null)
if [ -z "$R" ]; then           # never remount anything in the offline test
    case "$STICK_MNT" in
        /mnt/*|/tmp/mnt/*|/media/*) MNT_ERR=$(mount -o remount,rw "$STICK_MNT" 2>&1); MNT_RC="exit $?" ;;
    esac
fi
# Still mounted? Writing is no proof: with the stick gone its mount point can be left as a plain
# folder in RAM, and a mkdir -p there brings the log folder back.
stick_there() {
    [ -n "$R" ] || awk -v m="$STICK_MNT" '$2 == m { found = 1 } END { exit !found }' /proc/mounts
}
# External touch, not ': >': a failed redirection on a special builtin makes
# a POSIX shell exit on the spot, which would skip the error dialog.
if ! err=$(touch "$HERE/.write-test" 2>&1); then
    text="ERROR: cannot write to USB stick.\nMount: ${STICK_MNT:-unknown}"
    fail_note "cannot write to the stick" "$err" && text="$text\nThe reason is saved in the car."
    say 20 "$text"
    exit 3
fi
rm -f "$HERE/.write-test"

# [AU] start-up watch (read-only): if the stick is in while the unit is still starting, record
# kernel lines and processes every second, flushed to the stick, until 120 s of uptime. Catches
# what happens right before the unexplained restarts ~40 s after power-on (logs 057, 060).
BW_UP=$(cut -d" " -f1 "$R/proc/uptime" 2>/dev/null); BW_UP=${BW_UP%%.*}
if [ -f "$HERE/bootwatch.sh" ] && [ "${BW_UP:-999}" -lt 120 ]; then
    mkdir -p "$HERE/logs"
    CPHUD_DMESG=${CPHUD_DMESG:-dmesg} sh "$HERE/bootwatch.sh" "$HERE/logs/bootwatch-$(date +%Y%m%d-%H%M%S 2>/dev/null).txt" 120 < /dev/null > /dev/null 2>&1 &
fi

# --- no-tap sticks ---------------------------------------------------------------
# Stick still in? (offline test: a flag file stands in for the stick)
stick_here() {
    if [ -n "${CPHUD_STICK_FLAG:-}" ]; then [ -f "$CPHUD_STICK_FLAG" ]; return; fi
    [ -d "$HERE" ] || return 1
    [ -z "$STICK_MNT" ] && return 0
    awk -v m="$STICK_MNT" '$2 == m { f = 1 } END { exit !f }' /proc/mounts
}
installed_now() { installed_in "$SM_CONF" || installed_in "$SM_WCP"; }

# [AU] Optional iAP2 capture hook (with the CarPlay lane identify patch) bundled on the same stick
# (package.sh WITH_IAP2=1 puts its own installer in cphud-au/iap2/). It goes on
# the devicemanager service, separate from the HUD shims; see
# docs/ipoddev-iap2-hook.md.
IAP2_DIR=$HERE/iap2
IAP2_SO_DEV=/data_persist/iap2-hook/libpatch-ipoddev_full_auth.so
IAP2_LOGS=$R/data_persist/iap2-hook/logs
iap2_on_stick()  { [ -f "$IAP2_DIR/install.sh" ]; }
iap2_installed() { grep -q -F "$IAP2_SO_DEV" "$SM_CONF" "$SM_WCP" 2>/dev/null; }
iap2_current()   {
    iap2_installed &&
    [ "$(sed -n 's/^version=//p' "$R/data_persist/iap2-hook/install.state" 2>/dev/null)" = \
      "$(cat "$IAP2_DIR/VERSION" 2>/dev/null)" ]
}
# [2026-12-14] Files already copied by any earlier check on this stick, one "name size" per line.
# Seeded once from the logs/*/iap2-capture folders. Delete it to copy everything again.
IAP2_INDEX=$HERE/logs/iap2-copied.txt
iap2_copy_logs() {  # iap2_copy_logs <dest>: the capture so far, onto the stick
    [ -d "$IAP2_LOGS" ] || return 0
    # [2026-11-16] Only files that are new or changed size since the last copy, then sync. The old
    # "cp all ~300 files every 3 minutes" left the FAT stick corrupted when the ignition went off
    # mid-copy (chkdsk: 534 lost chains; copies after 067 came out as 0-byte files).
    # [2026-12-14] "Since the last copy" now spans checks: each check used to copy the whole
    # capture again into its new folder (run 040: 721 files, 113 MB, 166 s before recording and
    # the gauge could start). A file is copied when no earlier copy has its name and size; the
    # index gets the new entries only after the copies are synced.
    dest=$1
    mkdir -p "$dest" || return 0
    if [ ! -f "$IAP2_INDEX" ]; then
        for d in "$HERE"/logs/*/iap2-capture; do [ -d "$d" ] && ls -l "$d"; done 2>/dev/null |
            awk '$1 ~ /^-/ && NF >= 9 && !s[$NF " " $5]++ { print $NF " " $5 }' > "$IAP2_INDEX.tmp" 2>/dev/null &&
            mv -f "$IAP2_INDEX.tmp" "$IAP2_INDEX"
    fi
    todo=$(ls -l "$IAP2_LOGS" 2>/dev/null | awk -v idx="$IAP2_INDEX" '
        BEGIN { while ((getline l < idx) > 0) seen[l] = 1 }
        $1 ~ /^-/ && NF >= 9 && !(($NF " " $5) in seen) { print $NF "/" $5 }')
    n=0
    added=""
    for e in $todo; do
        f=${e%/*}
        cp "$IAP2_LOGS/$f" "$dest/$f" 2>/dev/null && { n=$((n + 1)); added="$added$f ${e##*/}
"; }
    done
    sync
    if [ -n "$added" ]; then printf '%s' "$added" >> "$IAP2_INDEX" 2>/dev/null; sync; fi
    echo "iap2 capture: $n new or changed of $(ls "$IAP2_LOGS" 2>/dev/null | wc -l) file(s) copied to $(basename "$dest"); the rest were copied by earlier checks" >> "$LOG/run.log"
}

# [14] Resident HiCar: its logs live in RAM (/tmp/cphud-hicar, lost at the next restart), so every
# check (and an uninstall, before it restarts the unit) copies them to the stick once, with a
# short status: is the daemon running, the installed files, the pairing record. A few MB at most.
HC_TMP=$R/tmp/cphud-hicar
hicar_copy_logs() {  # hicar_copy_logs <dest>
    [ -d "$HC_TMP" ] || [ -d "$R/data_persist/cphud-hicar" ] || return 0
    mkdir -p "$1" || return 0
    n=0
    for f in "$HC_TMP"/*; do
        [ -f "$f" ] || continue
        cp "$f" "$1/${f##*/}" 2>/dev/null && n=$((n + 1))
    done
    # 14.14: the usbmgr shim's AOA log and the aap_service CarLife gate's log (both in RAM)
    for f in "$R/tmp/cphud-usbmgr.log" "$R/tmp/cphud-carlife-gate.log"; do
        [ -f "$f" ] && cp "$f" "$1/${f##*/}" 2>/dev/null && n=$((n + 1))
    done
    # 14.3: the daemon also keeps the last sessions' logs on flash (they outlive a switch-off)
    if [ -d "$R/data_persist/cphud-hicar/last" ]; then
        mkdir -p "$1/last"
        for f in "$R/data_persist/cphud-hicar/last"/*; do
            [ -f "$f" ] || continue
            cp "$f" "$1/last/${f##*/}" 2>/dev/null && n=$((n + 1))
        done
    fi
    {
        echo "uptime $(cut -d' ' -f1 "$R/proc/uptime" 2>/dev/null) s, $(date 2>/dev/null)"
        echo "== processes"; ps 2>/dev/null | grep -E 'hicar|hicard|carlife' | grep -v grep
        echo "== service line"; grep -h -F 'cphud-hicar/hicard.sh' "$SM_CONF" "$SM_WCP" 2>/dev/null
        echo "== installed files"; ls -l "$R/data_persist/cphud-hicar" "$R/data_persist/cphud-hicar/state" 2>/dev/null
        echo "== md5"; (cd "$R/data_persist/cphud-hicar" 2>/dev/null && md5sum hicar-probe hicar-view hicar.conf hicard.sh guimount.sh hicar-button.js state/hichain.dat 2>/dev/null)
        echo "== home screen button (14.7)"; grep -F "systemApp.js" "$R/proc/mounts" 2>/dev/null || echo "systemApp.js not mounted over"
        echo "== usb (12d1/339b = Huawei/Honor)"; grep -l -E '^(12d1|339b)$' "$R"/sys/bus/usb/devices/*/idVendor 2>/dev/null
        echo "== CarLife (14.14)"; (cd "$R/data_persist/cphud-hicar" 2>/dev/null && md5sum carlife-probe carlife.conf 2>/dev/null; grep -v '^#' carlife.conf 2>/dev/null; ls carlife 2>/dev/null)
        [ -e "$R/tmp/cphud-carlife-claim" ] && echo "claim file present (stock AA kept off the CarLife phone)"
        for v in "$R"/sys/bus/usb/devices/*/idVendor; do [ -r "$v" ] && echo "${v%/idVendor} $(cat "$v" 2>/dev/null):$(cat "${v%/idVendor}/idProduct" 2>/dev/null)"; done
    } > "$1/status.txt" 2>/dev/null
    sync
    echo "resident HiCar: $n log file(s) from RAM copied to $(basename "$1")" >> "$LOG/run.log"
}

# Vehicle speed from the bus: the last com.jci.vbs.bcm CarSpeedResp seen in 2 s
# (raw; (raw - 10000) / 100 = km/h), empty if none arrived.
MON=${CPHUD_DBUS_MONITOR:-dbus-monitor}
car_speed_raw() {
    f=$R/tmp/cphud-speed.$$
    mkdir -p "$R/tmp"
    $MON --address unix:path=/tmp/dbus_service_socket \
        "type='signal',interface='com.jci.vbs.bcm',member='CarSpeedResp'" > "$f" 2>/dev/null &
    p=$!
    sleep 2
    kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
    awk '/member=CarSpeedResp/ { g = 1; next } g && $1 == "uint32" { v = $2; g = 0 } END { print v }' "$f" 2>/dev/null
    rm -f "$f"
}
# wait_parked <max seconds>: 0 once the car stands still (<= 0.5 km/h), 1 if not in time.
wait_parked() {
    tries=$(( $1 / 3 + 1 ))        # one try takes about 3 s
    while [ "$tries" -gt 0 ]; do
        v=$(car_speed_raw)
        case "$v" in ''|*[!0-9]*) ;; *) [ "$v" -le 10050 ] && return 0 ;; esac
        tries=$((tries - 1))
        [ "$tries" -gt 0 ] && sleep 1
    done
    return 1
}
AUTO=""
UPDATE=0
AUTO_FAILED=$HERE/auto_failed      # left by a failed automatic attempt: no retry
case "$ACTION" in
    auto-install|auto-uninstall)
        want=${ACTION#auto-}
        if [ -f "$AUTO_FAILED" ]; then
            say 8 "Automatic $want skipped: earlier attempt failed.\nLogs are on the USB stick."
            ACTION=probe
        elif [ "$want" = install ] && installed_now && \
             [ "$(state_get version)" = "$(cat "$HERE/VERSION" 2>/dev/null)" ] && \
             { ! iap2_on_stick || iap2_current; }; then
            ACTION=probe           # done: this stick now just checks and records
        elif [ "$want" = install ] && installed_now; then
            AUTO=install; UPDATE=1 # an older version (or no iAP2 hook yet): update it
        elif [ "$want" = uninstall ] && ! installed_now && ! iap2_installed; then
            say 6 "Not installed: nothing to remove."
            ACTION=probe
        else
            AUTO=$want
        fi ;;
esac
if [ -n "$AUTO" ]; then
    # Countdown with a way out that needs no touch: pull the stick.
    secs=$(tr -cd '0-9' 2>/dev/null < "$HERE/auto_countdown"); secs=${secs:-20}
    [ "$AUTO" = install ] && verb=INSTALLED || verb=REMOVED
    [ "$UPDATE" = 1 ] && verb=UPDATED     # no version here: jci-dialog cuts a line after 63 bytes
    left=$secs
    while [ "$left" -gt 0 ]; do
        say 5 "HUD patch will be $verb in $left s.\nRestarts when done.\nPull out the USB stick to cancel."
        stick_here || exit 0       # cancelled: nothing was changed
        left=$((left - 5))
    done
    stick_here || exit 0
    ACTION=$AUTO
fi

# RESULT.txt on the stick; returns non-zero if it could not be written.
rc=0
sig=""
saved=""
write_result() {
    if [ "$ACTION" = probe ]; then
        summary=$(grep '^RESULT' "$LOG/REPORT.txt" 2>/dev/null)
        [ -n "$sig" ] && summary="$summary
$sig"
        first=$(grep '^FAIL' "$LOG/REPORT.txt" 2>/dev/null | head -2)
    else
        summary="exit code $rc"
        first=$(grep 'ERROR' "$LOG/run.log" 2>/dev/null | head -2)
    fi
    fw="$(fw_version) $(fw_flavor)"
    if [ "$rc" -eq 0 ]; then status="OK"; else status="ERROR"; fi
    {
        echo "$status $ACTION"
        echo "$summary"
        echo "firmware: $fw"
        [ -n "$first" ] && echo "$first"
        echo "log folder: logs/$(basename "$LOG")"
    } > "$LOG/RESULT.txt.tmp" 2>/dev/null && mv -f "$LOG/RESULT.txt.tmp" "$LOG/RESULT.txt" 2>/dev/null
    r=$?
    sync
    return $r
}

# Numbered log folder on the stick: logs/001_probe_20261109-1830/
mkdir -p "$HERE/logs"
n=$(ls "$HERE/logs" 2>/dev/null | grep -c '^[0-9]')
n=$(printf '%03d' $((n + 1)))
LOG="$HERE/logs/${n}_${ACTION}_$(date +%Y%m%d-%H%M 2>/dev/null)"
mkdir -p "$LOG"
# Unit uptime when the stick was seen and when work began: tells a restart of
# the unit apart from a pulled stick when a log stops early.
{
    echo "stick seen at uptime ${START_UP:-unknown} s, waited $WAITED s"
    echo "started at uptime $(cut -d' ' -f1 "$R/proc/uptime" 2>/dev/null) s, $(date 2>/dev/null)"
} > "$LOG/start.txt" 2>/dev/null
# The write test only makes an empty file: a full or damaged stick can pass it and still take no data.
if [ ! -s "$LOG/start.txt" ] && stick_here; then
    fail_note "no log could be written to the stick" "$( { echo "(second try)" >> "$LOG/start.txt"; } 2>&1 )"
fi
fail_copy "$LOG/earlier-failures" >> "$LOG/start.txt" 2>/dev/null
sync

case "$ACTION" in
    probe)
        # The check itself starts 5 s after this point, as it did with the old 5-s note. Run 044
        # (2026-12-14) dropped the note after the wait note, started 5 s earlier, and the unit
        # restarted 10 s into the check, during the library scan, like the old restarts 7-12 s into
        # a check at power-on. 001-043 on that stick never broke there. So after the wait note the
        # 5 s are kept silently; without a wait the note shows as before.
        if [ "$WAITED" -gt 0 ]; then
            [ -z "$R" ] && sleep 5
        else
            say 5 "Read-only check started."
        fi
        sh "$HERE/probe.sh" "$LOG" > "$LOG/run.log" 2>&1; rc=$?
        write_result               # on the stick before recording starts
        # HiCar's few files first: run 007 (2026-12-08) was pulled during the ~16 MB iAP2 copy
        hicar_copy_logs "$LOG/hicar"
        iap2_copy_logs "$LOG/iap2-capture"
        # touchfix trial (au/touchfix): adds the touch releases the screen never
        # sends. Runs from RAM until the next restart; nothing on the unit is
        # changed. On only when cphud-au/touchfix_trial is 1 and the program is here.
        TF_BIN=$R/tmp/cphud-touchfix
        TF_LOG=$R/tmp/cphud-touchfix.log
        if [ "$(tr -cd '0-9' 2>/dev/null < "$HERE/touchfix_trial")" = 1 ] && [ -f "$HERE/touchfix" ]; then
            if pidof cphud-touchfix > /dev/null 2>&1; then
                echo "touchfix trial: already running" >> "$LOG/run.log"
            else
                mkdir -p "$R/tmp"
                cp "$HERE/touchfix" "$TF_BIN" 2>/dev/null && chmod 755 "$TF_BIN" &&
                    "$TF_BIN" --delay-ms 200 --wait-s 60 --log "$TF_LOG" < /dev/null > /dev/null 2>&1 &
                echo "touchfix trial: started" >> "$LOG/run.log"
                say 4 "Touch fix trial started.\nTry tapping the screen."
            fi
        fi
        # Touch / Wi-Fi / display diagnostics (read-only). cphud-au/touch_seconds (0 = skip test).
        # The diagnostics and recording scripts (diag.sh, uiprobe.sh, signals.sh, bootwatch.sh) are an
        # optional part of the stick (devkit/au/usb/cphud-au-diag, "diagnostics" in the stick maker);
        # without them the check stops after the report.
        [ -f "$HERE/diag.sh" ] && sh "$HERE/diag.sh" once "$LOG/diag" >> "$LOG/run.log" 2>&1
        # read-only survey for installing the gauge page later (au/ui): GUI, Opera, fonts, ports.
        # [2026-12-14] Once per stick and firmware (about 35 s on the car, run 040): skipped when an
        # earlier check on this stick already has a survey of the same firmware.
        fw_line=$(grep '^JCI_SW_VER=' "$R/jci/version.ini" 2>/dev/null)
        prev_ui=""
        for s in "$HERE"/logs/*/ui/ui-summary.txt; do
            # awk, not grep -x: the unit's BusyBox 1.19.2 grep has no -x (runs 046-047 surveyed again)
            [ -s "$s" ] && [ -n "$fw_line" ] &&
                awk -v l="$fw_line" '$0 == l { f = 1 } END { exit !f }' "$s" 2>/dev/null && prev_ui=$s
        done
        if [ -n "$prev_ui" ]; then
            echo "ui probe: skipped, this firmware's survey is already on the stick (${prev_ui#$HERE/})" >> "$LOG/run.log"
        elif [ -f "$HERE/uiprobe.sh" ]; then
            sh "$HERE/uiprobe.sh" "$LOG/ui" >> "$LOG/run.log" 2>&1
        fi
        tsecs=$(tr -cd '0-9' 2>/dev/null < "$HERE/touch_seconds"); tsecs=${tsecs:-15}
        [ -f "$HERE/diag.sh" ] || tsecs=0
        if [ "$tsecs" -gt 0 ]; then
            sh "$HERE/diag.sh" touch "$LOG/diag" "$tsecs" >> "$LOG/run.log" 2>&1 &
            tpid=$!
            say 4 "Touch test ($tsecs s):\ntap the screen 3 times, with pauses."
            wait "$tpid"
            say 3 "Touch test done."
        fi
        # HUD lane-display test (CarPlay lanes, phase 0): paints test lane arrows on
        # the HUD for about a minute, only while the car stands still. Display calls
        # only, nothing is stored. On when cphud-au/lane_test is 1 and hudlane is here.
        if [ "$(tr -cd '0-9' 2>/dev/null < "$HERE/lane_test")" = 1 ] && [ -f "$HERE/hudlane" ]; then
            if wait_parked "${CPHUD_PARK_WAIT:-120}"; then
                say 8 "HUD lane test (about 1 min): stay parked.\nNote which steps show lane arrows on the HUD."
                HL_BIN=$R/tmp/cphud-hudlane
                mkdir -p "$R/tmp"
                if cp "$HERE/hudlane" "$HL_BIN" 2>/dev/null && chmod 755 "$HL_BIN"; then
                    # The OEM bus libraries need their own folder on the library path.
                    LD_LIBRARY_PATH=/jci/lib:/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} \
                        "$HL_BIN" --log "$LOG/lane_test.log" < /dev/null > /dev/null 2>&1
                    echo "lane test: exit $?" >> "$LOG/run.log"
                fi
                rm -f "$HL_BIN"
                say 4 "HUD lane test done."
            else
                echo "lane test: skipped, the car did not stand still" >> "$LOG/run.log"
                say 4 "HUD lane test skipped: the car was moving."
            fi
        fi
        # Passive vehicle-signal recording until the stick is pulled.
        # cphud-au/capture_seconds = length of each saved part (0 = no recording).
        secs=$(tr -cd '0-9' 2>/dev/null < "$HERE/capture_seconds"); secs=${secs:-180}
        [ -f "$HERE/signals.sh" ] || secs=0
        # No recording: tell a waiting gauge (combo/gauge-after-hud.sh) that the check is over.
        [ "$secs" -gt 0 ] || : > "$LOG/check-done"
        if [ "$secs" -gt 0 ]; then
            say 3 "Recording vehicle signals.\nUnplug the USB stick to stop."
            LAST=/tmp/cphud-au-last.$$
            : > "$LAST"
            CPHUD_STICK_MNT=$STICK_MNT sh "$HERE/signals.sh" "$LOG/signals" "$secs" continuous 2>/dev/null |
            while read -r tag a b rest; do
                echo "$tag $a $b $rest" >> "$LOG/run.log" 2>/dev/null
                echo "$tag $a $b $rest" > "$LAST"
                case "$tag" in
                    SAVED) echo "$a $b" > "$LAST.saved"
                           stick_there || continue
                           # New kernel lines + Wi-Fi state for this part (flicker hunting).
                           sh "$HERE/diag.sh" snap "$LOG/diag" "$(printf 'part-%03d' "$a")" 2>/dev/null
                           [ -f "$TF_LOG" ] && cp "$TF_LOG" "$LOG/touchfix.log" 2>/dev/null
                           # HUD patch events (session drops, recoveries, speed source; no location).
                           [ -f "$R/tmp/carplay_bridge.log" ] && cp "$R/tmp/carplay_bridge.log" "$LOG/carplay_bridge.log" 2>/dev/null; sync
                           # iAP2 capture so far (the files keep growing during the drive)
                           iap2_copy_logs "$LOG/iap2-capture"
                           # [2026-12-14] Only the first part is announced (recording works), and not
                           # while the gauge trial is up: say() closes every dialog, the gauge's too.
                           [ "$a" = 1 ] && [ ! -d "$R/tmp/cphud-gauge-trial" ] &&
                               say 1 "Saved part $a ($(( (b + 30) / 60 )) min)" ;;
                esac
            done
            sig=$(cat "$LAST" 2>/dev/null)
            saved=$(cat "$LAST.saved" 2>/dev/null)
            rm -f "$LAST" "$LAST.saved"
        fi
        ;;
    install|uninstall)
        [ "$ACTION" = install ] && say 3 "Installing...\nKeep power on and USB stick in." \
                                || say 3 "Removing...\nKeep power on and USB stick in."
        [ "$ACTION" = install ] && sh "$HERE/probe.sh" "$LOG/probe-before" > /dev/null 2>&1
        hicar_copy_logs "$LOG/hicar"   # before the restart wipes them (an update or a removal)
        # Run the installer from a RAM copy, so a stick pulled now cannot cut a
        # script off half-way (each step on the unit is a whole-file swap anyway).
        S=$R/tmp/cphud-au-run
        rm -rf "$S"; mkdir -p "$S"
        for f in common.sh install.sh uninstall.sh "$SO_NAME" "$NAVI_SO_NAME" \
                 "$AA_SO_NAME" "$AAS_SO_NAME" "$UM_SO_NAME" "$AA_CONF_NAME" MD5SUMS VERSION region; do
            [ -f "$HERE/$f" ] && cp "$HERE/$f" "$S/"
        done
        # [14] the resident HiCar folder (install.sh looks for $HERE/hicar): without it the RAM
        # copy installed the HUD and silently skipped HiCar ("no hicar/ in the package").
        if [ -d "$HERE/hicar" ] && ! cp -R "$HERE/hicar" "$S/hicar"; then
            echo "ERROR: could not copy hicar/ to $S" > "$LOG/run.log"; rm -f "$S/$ACTION.sh"
        fi
        if [ -f "$S/$ACTION.sh" ] && [ -f "$S/common.sh" ]; then
            sh "$S/$ACTION.sh" > "$LOG/run.log" 2>&1; rc=$?
        else
            echo "ERROR: could not copy the $ACTION scripts to $S" > "$LOG/run.log"; rc=4
        fi
        rm -rf "$S"
        # [AU] Bundled iAP2 capture hook: installed after the HUD shims, removed
        # with them (its capture is copied to the stick first). Also from a RAM copy.
        if [ "$rc" -eq 0 ] && [ -f "$IAP2_DIR/$ACTION.sh" ] &&
           { [ "$ACTION" = install ] || iap2_installed; }; then
            [ "$ACTION" = uninstall ] && iap2_copy_logs "$LOG/iap2-capture"
            IS=$R/tmp/cphud-iap2-run
            rm -rf "$IS"; mkdir -p "$IS"
            cp "$IAP2_DIR"/* "$IS/" 2>/dev/null
            CMU_ROOT=$R sh "$IS/$ACTION.sh" > "$LOG/iap2.log" 2>&1; rc=$?
            [ "$rc" -ne 0 ] && echo "ERROR: iAP2 capture hook $ACTION failed (exit $rc), see iap2.log" >> "$LOG/run.log"
            rm -rf "$IS"
        fi
        if [ "$ACTION" = uninstall ] && [ "$rc" -eq 0 ] && [ -d "$FAIL_DIR" ]; then
            rm -f "$FAIL_DIR"/*.txt "$FAIL_DIR"/sent/*.txt               # copied to the stick above
            rmdir "$FAIL_DIR/sent" "$FAIL_DIR" 2>/dev/null
        fi
        # A failed automatic attempt is not retried on the next start-up.
        if [ -n "$AUTO" ] && [ "$rc" -ne 0 ]; then
            echo "automatic $ACTION failed (exit $rc), log: logs/$(basename "$LOG")" > "$AUTO_FAILED" 2>/dev/null
        fi
        ;;
    *)
        echo "unknown action $ACTION" > "$LOG/run.log"; rc=2 ;;
esac

write_result; wrote=$?
# Not a pulled stick: it is still there and stopped taking data on the way.
[ "$wrote" -eq 0 ] || ! stick_here || ! stick_there ||
    fail_note "the result could not be written to the stick (action exit $rc)" "$( { echo >> "$LOG/RESULT.txt.tmp"; } 2>&1 )"
if ! { [ "$wrote" -eq 0 ] && stick_there; } && [ "$ACTION" = probe ]; then
    # Normal end of a recording: the stick was pulled, so nothing more can be
    # written. Everything up to the last "Saved part" note is on the stick.
    n_saved=0; t_saved=0
    [ -n "${saved:-}" ] && { set -- $saved; n_saved=$1; t_saved=$2; }
    say 4 "Recording stopped.\n$n_saved part(s) saved, $(( (t_saved + 30) / 60 )) min."
    exit 0
fi

# The full result (firmware, counts) is in RESULT.txt; the note has the outcome only. A failure keeps
# its reason and the log folder.
if [ "$rc" -eq 0 ]; then
    case "$ACTION" in install) text="Installed." ;; uninstall) text="Removed." ;; *) text="Check OK." ;; esac
else
    text="ERROR: $ACTION failed (exit $rc)."
    [ -z "$first" ] || text="$text\n$(echo "$first" | sed 's/$/\\n/' | tr -d '\n' | sed 's/\\n$//')"
    text="$text\nLog: logs/$(basename "$LOG")"
fi
if [ "$rc" -eq 0 ] && [ "$ACTION" != probe ]; then
    say 12 "${text}\nRestarting now."
    sync
    if [ -n "$R" ]; then : > "$R/tmp/rebooted"; else reboot; fi
else
    say 20 "$text"
fi
exit "$rc"
