#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# say.sh <chinese> <english> [seconds] for the resident HiCar (14): only what the driver must act
# on reaches the centre display (the PIN to type on a new phone, an error); every other note of
# the probe is left out (its log has them). HICAR_SAY_ALL=1 shows them all (as on the probe stick).
case "$1$2" in
    *连接码*|*配对码*|*PIN*|*错误*|*ERROR*) ;;
    *) [ -n "${HICAR_SAY_ALL:-}" ] || exit 0 ;;
esac
DLG=${HICAR_DLG:-/jci/tools/jci-dialog}
killall -q jci-dialog 2>/dev/null
if [ -n "${HICAR_DLGFONT:-}" ]; then
    LD_PRELOAD="$HICAR_DLGFONT" "$DLG" --info --title="HiCar" --text="$1" --no-cancel &
else
    "$DLG" --info --title="HiCar" --text="$2" --no-cancel &
fi
pid=$!
sleep "${3:-8}"
kill "$pid" 2>/dev/null
exit 0
