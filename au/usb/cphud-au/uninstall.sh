#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Remove the Australian CarPlay HUD shim. Reverts only what install.sh recorded
# in $STATE; it never copies an old backup over a live file, so changes made by
# other mods since the install are kept. The backups in $BAK_DIR stay on the
# unit for manual recovery.
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/common.sh"
set -u

die() { echo "$TAG ERROR: $*"; remount ro 2>/dev/null; exit 1; }

[ -f "$SM_CONF" ] || die "not a Mazda CMU"
ldp_added=$(state_get ldp_added); ldp_added=${ldp_added:-0}
rb_changed=$(state_get rb_changed); rb_changed=${rb_changed:-0}
navi_changed=$(state_get navi_changed); navi_changed=${navi_changed:-0}
nrb_changed=$(state_get navi_rb_changed); nrb_changed=${nrb_changed:-0}
arb_changed=$(state_get aa_rb_changed); arb_changed=${arb_changed:-0}
asrb_changed=$(state_get aas_rb_changed); asrb_changed=${asrb_changed:-0}
umrb_changed=$(state_get um_rb_changed); umrb_changed=${umrb_changed:-0}
aa_xml=$(state_get aa_xml)
[ -f "$STATE" ] || log "no state file: removing preload lines only"

TMP=/tmp/cphud-au.$$
rm -rf "$TMP"; mkdir -p "$TMP" || die "mkdir $TMP failed"

# Build the reverted copy of one sm config into $TMP/out. Returns 1 if the
# file carries nothing of ours.
revert_conf() {
    c=$1
    installed_in "$c" || return 1
    # Remove our preload; remove the LD_LIBRARY_PATH line only if we added it,
    # and only the one inside jciCARPLAY directly after our preload.
    awk -v so="$SO_DEV" -v nso="$NAVI_SO_DEV" -v aso="$AA_SO_DEV" -v asso="$AAS_SO_DEV" \
            -v uso="$UM_SO_DEV" -v hso="$HC_SVC_DEV" -v ldp="$ldp_added" -v val="$LDP_LINE_VALUE" '
        index($0, so) { drop_next = (ldp == 1); next }
        index($0, nso) || index($0, aso) || index($0, asso) || index($0, uso) || index($0, hso) { drop_next = 0; next }
        drop_next && index($0, "env_name=\"LD_LIBRARY_PATH\"") && index($0, val) { drop_next = 0; next }
        { drop_next = 0; print }
    ' "$c" > "$TMP/out" || return 2
    if [ "$rb_changed" = 1 ]; then
        sed -i '/<service .*name="jciCARPLAY"/ s/reset_board="no"/reset_board="yes"/' "$TMP/out"
    fi
    if [ "$nrb_changed" = 1 ]; then
        sed -i '/<service .*name="jcinavi"/ s/reset_board="no"/reset_board="yes"/' "$TMP/out"
    fi
    if [ "$arb_changed" = 1 ]; then
        sed -i '/<service .*name="jciAAPA"/ s/reset_board="no"/reset_board="yes"/' "$TMP/out"
    fi
    if [ "$asrb_changed" = 1 ]; then
        sed -i '/<service .*name="aap_service"/ s/reset_board="no"/reset_board="yes"/' "$TMP/out"
    fi
    if [ "$umrb_changed" = 1 ]; then
        sed -i '/<service .*name="jciUSBMGR"/ s/reset_board="no"/reset_board="yes"/' "$TMP/out"
    fi
    hc_n=$(grep -c "$HC_SVC_DEV" "$c")   # [14] our resident HiCar service: one whole service on its line
    [ $(($(grep -c '<service ' "$c") - hc_n)) = "$(grep -c '<service ' "$TMP/out")" ] || return 2
    [ $(($(grep -c '</service>' "$c") - hc_n)) = "$(grep -c '</service>' "$TMP/out")" ] || return 2
    installed_in "$TMP/out" && return 2
    return 0
}

remount rw || die "remount rw failed"

for c in "$SM_CONF" "$SM_WCP"; do
    [ -f "$c" ] || continue
    revert_conf "$c"; r=$?
    case $r in
        0) cp "$TMP/out" "$c.cphud-new" && sync && mv -f "$c.cphud-new" "$c" \
               || die "write $c failed"
           log "$c: preload removed" ;;
        1) ;;
        *) die "$c: sanity check failed; left untouched (backup in $BAK_DIR)" ;;
    esac
done

if [ "$navi_changed" = 1 ] && grep -q '<name>NaviSupported</name><value>TRUE</value>' "$MASTER"; then
    sed 's#<name>NaviSupported</name><value>TRUE</value>#<name>NaviSupported</name><value>FALSE</value>#' \
        "$MASTER" > "$TMP/master" && cp "$TMP/master" "$MASTER.cphud-new" && sync \
        && mv -f "$MASTER.cphud-new" "$MASTER" && log "NaviSupported TRUE -> FALSE (as before install)"
fi

# Android Auto navigation subscription: back to stock where install turned it on and it is
# still exactly our two lines.
for x in $aa_xml; do
    f=$R/etc/$x
    [ "$(aa_xml_state "$f")" = ours ] || { log "$x: navigation block changed since install; left alone"; continue; }
    aa_xml_off "$f" "$TMP/$x" && [ "$(aa_xml_state "$TMP/$x")" = stock ] \
        && cp "$TMP/$x" "$f.cphud-new" && sync && mv -f "$f.cphud-new" "$f" \
        && log "$x: navigation subscription back to stock"
done

rm -f "$SO_DST" "$NAVI_SO_DST" "$AA_SO_DST" "$AAS_SO_DST" "$UM_SO_DST" "$AA_CONF_DST" "$STATE"
if [ -d "$HC_DIR" ]; then   # [14] resident HiCar: its files go, the pairing record is kept with the backups
    [ -s "$HC_DIR/state/hichain.dat" ] && mkdir -p "$BAK_DIR" && cp -f "$HC_DIR/state/hichain.dat" "$BAK_DIR/hichain.dat" \
        && log "HiCar pairing record kept as $BAK_DIR/hichain.dat"
    rm -rf "$HC_DIR" && log "removed $HC_DIR"
fi
rm -rf "$TMP"
sync
remount ro 2>/dev/null

echo
log "=== VERIFY ==="
for c in "$SM_CONF" "$SM_WCP"; do
    [ -f "$c" ] && log "$c: $(grep -c -e "$SO_DEV" -e "$NAVI_SO_DEV" -e "$AA_SO_DEV" -e "$AAS_SO_DEV" -e "$UM_SO_DEV" -e "$HC_SVC_DEV" "$c") line(s) of ours"
done
for x in $AA_XML; do [ -f "$x" ] && log "$(basename "$x"): navigation subscription $(aa_xml_state "$x")"; done
log "NaviSupported=$(grep -oE '<name>NaviSupported</name><value>[A-Z]+' "$MASTER" | grep -oE '[A-Z]+$')"
log "backups kept in $BAK_DIR"
log "DONE. The unit restarts to unload the shim."
