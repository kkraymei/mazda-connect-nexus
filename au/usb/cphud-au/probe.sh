#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# READ-ONLY probe. Collects what the installer depends on and writes a report
# to the USB stick. It never remounts, edits, copies to or deletes anything on
# the head unit.
#
# Usage: probe.sh <output dir on the stick>
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/common.sh"

OUT=${1:?output dir}
mkdir -p "$OUT/files" "$OUT/bin"

{
    echo "== cphud-au probe $(cat "$HERE/VERSION" 2>/dev/null)"
    date
    echo
    echo "== compatibility"
    preflight
    echo
    echo "RESULT: $N_FAIL fail, $N_WARN warn"
} > "$OUT/REPORT.txt" 2>&1

# Path of the OEM jciCARPLAY library named in the active sm config.
carplay_lib() {
    p=$(carplay_open_line "$CONF" | grep -oE 'path="[^"]*"' | cut -d'"' -f2)
    [ -n "$p" ] && echo "$R$p"
}

{
    echo "== /jci/version.ini"; cat "$VERSION_INI"
    echo; echo "== uname"; uname -a
    echo; echo "== mounts"; mount
    echo; echo "== df"; df -k
    echo; echo "== board type"; pick_conf; echo "get_board_type.sh=$BOARD_TYPE conf=$CONF"
    echo; echo "== jciCARPLAY block ($CONF)"; carplay_block "$CONF"
    echo; echo "== jciCARPLAY block ($OTHER)"; [ -f "$OTHER" ] && carplay_block "$OTHER"
    echo; echo "== all LD_PRELOAD / LD_LIBRARY_PATH lines"
    grep -n 'LD_PRELOAD\|LD_LIBRARY_PATH' "$SM_CONF" "$SM_WCP" 2>/dev/null
    echo; echo "== NaviSupported"; grep -n 'NaviSupported' "$MASTER" 2>/dev/null
    echo; echo "== other mods on /data_persist"
    ls -la "$R/data_persist" 2>/dev/null
    for d in oem-aa-mod cp-hud-mod hud-mod-backup cphud-au; do
        [ -d "$R/data_persist/$d" ] && { echo "-- /data_persist/$d"; ls -la "$R/data_persist/$d"; }
    done
    echo; echo "== processes"
    ps | grep -i 'carplay\|aapa\|ipoddev\|jcinavi\|NNG\|sshd\|splim' | grep -v grep
    echo; echo "== navigation SD card"
    ls /mnt 2>/dev/null; ls -d /mnt/sd_nav* /tmp/mnt/sd_nav* 2>/dev/null
    echo; echo "== USB devices"; grep -E '^[TSP]:' /sys/kernel/debug/usb/devices 2>/dev/null | head -60
} > "$OUT/system.txt" 2>&1

# md5 of every file the shim or installer touches or depends on.
pick_conf
CPLIB=$(carplay_lib)
{
    for f in "$SM_CONF" "$SM_WCP" "$MASTER" \
             "$R/usr/lib/libdevmgr_interface.so" "$R/jci/lib/libjcicarplay_client.so" \
             "$(find_lib libjcidbus.so)" "$(find_lib libjcivbsnaviclient.so)" \
             "$R/usr/bin/ipoddev_full_auth" "$R/jci/navi/svcjcinavi.so" "$CPLIB"; do
        [ -n "$f" ] && [ -f "$f" ] && md5sum "$f"
    done
} > "$OUT/md5.txt" 2>&1

# Copies for offline comparison against the builds the upstream shim was tested on.
for f in "$SM_CONF" "$SM_WCP" "$MASTER" "$VERSION_INI"; do
    [ -f "$f" ] && cp "$f" "$OUT/files/" 2>/dev/null
done
for f in "$R/usr/lib/libdevmgr_interface.so" "$R/jci/lib/libjcicarplay_client.so" \
         "$(find_lib libjcidbus.so)" "$(find_lib libjcivbsnaviclient.so)" "$CPLIB"; do
    [ -n "$f" ] && [ -f "$f" ] && cp "$f" "$OUT/bin/" 2>/dev/null
done

# Every SMDB table that exists, read once (all entries, "name (type, size): value").
# The names come from /dev/shm only: smdb-read on an unknown name would create it.
# Position fields are hidden unless cphud-au/gps = 1 (see smdb_hide_position).
GPS=$(gps_setting)
SMDB_READ=${CPHUD_SMDB_READ:-$R/jci/smdb/smdb-read}
SHM=${CPHUD_SHM:-/dev/shm}
mkdir -p "$OUT/smdb"
ls -la "$SHM" > "$OUT/smdb/dev-shm.txt" 2>&1
if [ -x "$SMDB_READ" ]; then
    for p in "$SHM"/smdb_*; do
        [ -e "$p" ] || continue
        t=${p##*/smdb_}
        LD_LIBRARY_PATH=/jci/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} "$SMDB_READ" -n "$t" 2>&1 | smdb_hide_position "$GPS" > "$OUT/smdb/$t.txt"
    done
fi
echo "SMDB tables dumped: $(ls "$OUT/smdb" | grep -c '\.txt$' | awk '{ print $1 - 1 }')" >> "$OUT/REPORT.txt"
sync

grep '^RESULT' "$OUT/REPORT.txt"
[ "$N_FAIL" -eq 0 ]
