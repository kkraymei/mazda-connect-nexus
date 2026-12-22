#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# cphud resident HiCar (14.7): the HiCar button in the home screen (hicar-button.js). An sm.conf
# "process" service with no dependency, so it runs long before Opera (which waits for stage_2): it
# appends hicar-button.js to the stock systemApp.js in RAM and bind-mounts that copy over the stock
# file, which Opera reads when it starts. Opera does not wait for this service; whatever goes wrong,
# Opera loads the stock file and there is just no button. Nothing on flash changes; a restart without
# this service (uninstall) is stock again. Only the systemApp.js of ADR 74.00.324A (md5 below).
# Log: /tmp/cphud-hicar/gui.log (the stick check copies it).
#   GUIMOUNT_ROOT=<dir>: offline tests (every path under it, no mount: the copy is only made);
#   GUIMOUNT_STOCK_MD5, GUIMOUNT_WAIT (half seconds): offline tests only.
R=${GUIMOUNT_ROOT:-}
DIR=$(cd "$(dirname "$0")" && pwd)
F=/jci/gui/apps/system/js/systemApp.js
STOCK=${GUIMOUNT_STOCK_MD5:-383d7e688256e09b825ced9e3eb69ee9}
W=$R/tmp/cphud-hicar-gui
LOGD=$R/tmp/cphud-hicar
LOG=$LOGD/gui.log
mkdir -p "$W" "$LOGD" 2>/dev/null
up() { cut -d' ' -f1 "$R/proc/uptime" 2>/dev/null || echo '?'; }
note() { echo "$(up) $*" >> "$LOG"; }
note "guimount start"

# /data_persist (this folder) may not be there yet this early: wait up to 30 s for the overlay
i=0
while [ ! -s "$DIR/hicar-button.js" ] && [ $i -lt "${GUIMOUNT_WAIT:-60}" ]; do sleep 0.5; i=$((i + 1)); done
[ -s "$DIR/hicar-button.js" ] || { note "no hicar-button.js in $DIR: no button"; exit 0; }
if awk -v p="$F" '$2 == p { found = 1 } END { exit found ? 0 : 1 }' "$R/proc/mounts" 2>/dev/null; then
    note "$F is mounted over already: nothing to do"; exit 0
fi
got=$(md5sum "$R$F" 2>/dev/null | cut -d' ' -f1)
[ "$got" = "$STOCK" ] || { note "$F is not the stock file (md5 ${got:-none}): no button"; exit 0; }
pidof opera > /dev/null 2>&1 && note "Opera runs already: the button comes only if it has not read $F yet"
{ cat "$R$F"; printf '\n'; cat "$DIR/hicar-button.js"; } > "$W/systemApp.js.new" && mv -f "$W/systemApp.js.new" "$W/systemApp.js" \
    || { note "could not build the copy in $W: no button"; exit 0; }
chmod 644 "$W/systemApp.js"
if [ -n "$R" ]; then note "test root: copy made, not mounted"; exit 0; fi
if mount -o bind "$W/systemApp.js" "$F"; then note "mounted the button over $F"
else note "mount failed: no button"; fi
exit 0
