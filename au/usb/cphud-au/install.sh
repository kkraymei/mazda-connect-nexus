#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Install the CarPlay-only HUD shim (Australian build) on a Mazda CMU150,
# firmware 74.00.324. Run as root on the unit, from the folder holding
# libpatch-blmjcicarplay.so and MD5SUMS.
#
# Changes, all recorded in $STATE so uninstall.sh reverts exactly these:
#   1. copies the shim to /data_persist/cphud-au/
#   2. in the active sm config, adds LD_PRELOAD (and LD_LIBRARY_PATH if the
#      service lacks it) inside the jciCARPLAY <service>, and sets that
#      service's reset_board to "no" so a shim fault cannot reboot-loop the unit
#   3. sets NaviSupported=TRUE in /etc/devmgr_config_master.xml
#   4. if the package carries libpatch-svcjcinavi.so (speed-limit sign) and the
#      jcinavi service can take it: copies it next to the shim, adds its
#      LD_PRELOAD inside the jcinavi <service>, and sets jcinavi's reset_board
#      to "no" so a fault there cannot reboot-loop the unit either
#   5. [0.3.5] if the package carries the Android Auto shims and jciAAPA can take
#      them: copies libpatch-blmjciaapa.so (+ libpatch-aap_service.so when
#      aap_service can take it) and libpatch.conf, adds their LD_PRELOADs inside
#      jciAAPA / aap_service, sets those services' reset_board to "no", and in
#      /etc/aap_system_attributes*.xml turns the navigation subscription on (two
#      lines: <subscribe>TRUE</subscribe> + <cluster_type>ENUM</cluster_type>)
#   7. [14] if the package carries hicar/ (resident HiCar): copies it to /data_persist/cphud-hicar/
#      (with the probe stick's pairing record when the stick has one) and adds one "process" service
#      that starts its daemon after stage_wifi (reset_board="no", exit_allowed); see au/usb/cphud-hicar.
#      [14.7] The same line holds a second one, cphud_hicar_gui (guimount.sh: the HiCar home button).
#   6. [0.3.9] if the package carries libpatch-svcjciusbmgr.so and jciUSBMGR is the known build:
#      copies it, adds its LD_PRELOAD inside jciUSBMGR and sets that service's reset_board to
#      "no". It stops usbmgr switching Huawei / Honor phones into Android accessory mode (HiCar).
# It does NOT start sshd, set passwords, or install any wireless-CarPlay change.
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/common.sh"
set -u

die() { echo "$TAG ERROR: $*"; remount ro 2>/dev/null; exit 1; }

# --- gate: same read-only checks as the probe ----------------------------------
preflight
[ "$N_FAIL" -eq 0 ] || die "$N_FAIL check(s) failed (see above); nothing was changed"

[ -f "$HERE/$SO_NAME" ] || die "missing $HERE/$SO_NAME"
want=$(awk -v n="$SO_NAME" '$2 == n { print $1 }' "$HERE/MD5SUMS" 2>/dev/null)
got=$(md5sum "$HERE/$SO_NAME" | cut -d' ' -f1)
[ -n "$want" ] && [ "$want" = "$got" ] || die "$SO_NAME md5 $got does not match MD5SUMS (${want:-none}); recreate the stick"
log "package $(cat "$HERE/VERSION" 2>/dev/null), shim md5 $got"

pick_conf

# Speed-limit shim: optional. Skipped (with a note) when the package lacks it
# or jcinavi cannot take it; the HUD arrow is installed either way.
navi_want=""; navi_add=0
if [ -f "$HERE/$NAVI_SO_NAME" ]; then
    navi_want=$(awk -v n="$NAVI_SO_NAME" '$2 == n { print $1 }' "$HERE/MD5SUMS" 2>/dev/null)
    navi_got=$(md5sum "$HERE/$NAVI_SO_NAME" | cut -d' ' -f1)
    [ -n "$navi_want" ] && [ "$navi_want" = "$navi_got" ] \
        || die "$NAVI_SO_NAME md5 $navi_got does not match MD5SUMS (${navi_want:-none}); recreate the stick"
    if why=$(navi_ok "$CONF"); then
        navi_add=1
    else
        log "speed-limit shim skipped: $why"
    fi
else
    log "no $NAVI_SO_NAME in the package: HUD without the speed-limit sign"
fi

# Android Auto HUD: optional too. blmjciaapa needs jciAAPA; aap_service (GAL 1.6, lanes) is a
# further option. Without aap_service the copied libpatch.conf says use_protocol_v1_6 = false.
pkg_md5() {  # pkg_md5 <file in the package>: sets PKG_MD5 to its checked md5, or stops the install
    PKG_MD5=$(awk -v n="$1" '$2 == n { print $1 }' "$HERE/MD5SUMS" 2>/dev/null)
    _g=$(md5sum "$HERE/$1" | cut -d' ' -f1)
    [ -n "$PKG_MD5" ] && [ "$PKG_MD5" = "$_g" ] || die "$1 md5 $_g does not match MD5SUMS (${PKG_MD5:-none}); recreate the stick"
}
aa_add=0; aas_add=0; aa_want=""; aas_want=""; aconf_want=""
if [ -f "$HERE/$AA_SO_NAME" ] && [ -f "$HERE/$AA_CONF_NAME" ]; then
    pkg_md5 "$AA_SO_NAME"; aa_want=$PKG_MD5
    pkg_md5 "$AA_CONF_NAME"; aconf_want=$PKG_MD5
    if why=$(aa_ok "$CONF"); then
        aa_add=1
        if [ -f "$HERE/$AAS_SO_NAME" ]; then
            pkg_md5 "$AAS_SO_NAME"; aas_want=$PKG_MD5
            if why=$(aas_ok "$CONF"); then aas_add=1; else log "Android Auto lanes skipped: $why"; fi
        fi
    else
        log "Android Auto HUD skipped: $why"
    fi
else
    log "no $AA_SO_NAME in the package: CarPlay HUD only"
fi

# [0.3.9] HiCar usbmgr shim: optional, independent of the HUD shims.
um_add=0; um_want=""
if [ -f "$HERE/$UM_SO_NAME" ]; then
    pkg_md5 "$UM_SO_NAME"; um_want=$PKG_MD5
    if why=$(um_ok "$CONF"); then um_add=1; else log "HiCar usbmgr shim skipped: $why"; fi
else
    log "no $UM_SO_NAME in the package: usbmgr left alone"
fi

# [14] resident HiCar: optional too. Needs the stage_wifi service (it starts after it) and the usbmgr
# shim (without it usbmgr switches the phone to accessory mode); no service of that name but ours.
hc_add=0
if [ -d "$HERE/hicar" ]; then
    if [ "$um_add" -ne 1 ]; then log "resident HiCar skipped: it needs the usbmgr shim"
    elif ! grep -q '<service [^>]*name="stage_wifi"' "$CONF" || ! grep -q '<service [^>]*name="start_wifi"' "$CONF"; then log "resident HiCar skipped: no stage_wifi / start_wifi service in $CONF"
    elif not_ours "$CONF" | grep -q "name=\"$HC_NAME\"\|name=\"$HC_GUI_NAME\""; then log "resident HiCar skipped: $CONF already has a $HC_NAME / $HC_GUI_NAME service that is not ours"
    elif ! (cd "$HERE/hicar" && md5sum -c MD5SUMS > /dev/null 2>&1); then die "hicar/: files do not match their MD5SUMS"
    else hc_add=1; fi
else
    log "no hicar/ in the package: no resident HiCar"
fi

# --- build the new sm config in /tmp and verify it before touching anything ---
TMP=/tmp/cphud-au.$$
rm -rf "$TMP"; mkdir -p "$TMP" || die "mkdir $TMP failed"

ldp_added=0
carplay_block "$CONF" | grep -q 'env_name="LD_LIBRARY_PATH"' || ldp_added=1
rb_changed=0
carplay_open_line "$CONF" | grep -q 'reset_board="yes"' && rb_changed=1
navi_changed=0
grep -q '<name>NaviSupported</name><value>FALSE</value>' "$MASTER" && navi_changed=1
nrb_changed=0
[ "$navi_add" -eq 1 ] && navi_open_line "$CONF" | grep -q 'reset_board="yes"' && nrb_changed=1
arb_changed=0
[ "$aa_add" -eq 1 ] && svc_open_line "$CONF" jciAAPA | grep -q 'reset_board="yes"' && arb_changed=1
asrb_changed=0
[ "$aas_add" -eq 1 ] && svc_open_line "$CONF" aap_service | grep -q 'reset_board="yes"' && asrb_changed=1
umrb_changed=0
[ "$um_add" -eq 1 ] && svc_open_line "$CONF" jciUSBMGR | grep -q 'reset_board="yes"' && umrb_changed=1
# Android Auto XMLs still stock: turned on below (only with the AA shim).
xml_todo=""
if [ "$aa_add" -eq 1 ]; then
    for x in $AA_XML; do [ "$(aa_xml_state "$x")" = stock ] && xml_todo="$xml_todo $(basename "$x")"; done
fi

# Re-install over our own install: what the first install changed must stay
# recorded, otherwise uninstall would not revert it.
ldp_rec=$ldp_added; rb_rec=$rb_changed; navi_rec=$navi_changed; nrb_rec=$nrb_changed
arb_rec=$arb_changed; asrb_rec=$asrb_changed; xml_rec=$xml_todo; umrb_rec=$umrb_changed
if installed_in "$CONF" && [ -f "$STATE" ]; then
    [ "$(state_get um_rb_changed)" = 1 ] && umrb_rec=1
    [ "$(state_get ldp_added)" = 1 ] && ldp_rec=1
    [ "$(state_get rb_changed)" = 1 ] && rb_rec=1
    [ "$(state_get navi_changed)" = 1 ] && navi_rec=1
    [ "$(state_get navi_rb_changed)" = 1 ] && nrb_rec=1
    [ "$(state_get aa_rb_changed)" = 1 ] && arb_rec=1
    [ "$(state_get aas_rb_changed)" = 1 ] && asrb_rec=1
    for x in $(state_get aa_xml); do case " $xml_rec " in *" $x "*) ;; *) xml_rec="$xml_rec $x" ;; esac; done
    log "re-install: keeping the first install's record (ldp=$ldp_rec rb=$rb_rec navi=$navi_rec navi_rb=$nrb_rec aa_rb=$arb_rec aas_rb=$asrb_rec um_rb=$umrb_rec aa_xml=${xml_rec:- none})"
fi
umrb_restore=0
[ "$um_add" -eq 0 ] && [ "$umrb_rec" = 1 ] && umrb_restore=1
# A re-install that now skips the speed-limit shim must still put back a
# jcinavi reset_board the first install changed. Same for the Android Auto services and XMLs.
nrb_restore=0
[ "$navi_add" -eq 0 ] && [ "$nrb_rec" = 1 ] && nrb_restore=1
arb_restore=0
[ "$aa_add" -eq 0 ] && [ "$arb_rec" = 1 ] && arb_restore=1
asrb_restore=0
[ "$aas_add" -eq 0 ] && [ "$asrb_rec" = 1 ] && asrb_restore=1
xml_restore=""
[ "$aa_add" -eq 0 ] && xml_restore=$xml_rec

PRE="            <environ_var env_name=\"LD_PRELOAD\" env_value=\"$SO_DEV\"/>"
LDP="            <environ_var env_name=\"LD_LIBRARY_PATH\" env_value=\"$LDP_LINE_VALUE\"/>"
NPRE="            <environ_var env_name=\"LD_PRELOAD\" env_value=\"$NAVI_SO_DEV\"/>"
APRE="            <environ_var env_name=\"LD_PRELOAD\" env_value=\"$AA_SO_DEV\"/>"
ASPRE="            <environ_var env_name=\"LD_PRELOAD\" env_value=\"$AAS_SO_DEV\"/>"
UPRE="            <environ_var env_name=\"LD_PRELOAD\" env_value=\"$UM_SO_DEV\"/>"

# Drop any earlier line of ours (re-install), then insert after the opening tags.
not_ours "$CONF" | awk -v pre="$PRE" -v ldp="$LDP" -v addldp="$ldp_added" \
        -v npre="$NPRE" -v addnavi="$navi_add" -v apre="$APRE" -v addaa="$aa_add" \
        -v aspre="$ASPRE" -v addaas="$aas_add" -v upre="$UPRE" -v addum="$um_add" \
        -v hcl="$HC_LINE" -v addhc="$hc_add" '
    /<service / && /name="start_wifi"/ && addhc == 1 { print hcl; h++ }
    { print }
    /<service / && /name="jciCARPLAY"/ { print pre; if (addldp == 1) print ldp; n++ }
    /<service / && /name="jcinavi"/ && addnavi == 1 { print npre; m++ }
    /<service / && /name="jciAAPA"/ && addaa == 1 { print apre; a++ }
    /<service / && /name="aap_service"/ && addaas == 1 { print aspre; s++ }
    /<service / && /name="jciUSBMGR"/ && addum == 1 { print upre; u++ }
    END { if (n != 1 || m != addnavi || a != addaa || s != addaas || u != addum || h != addhc) exit 3 }
' > "$TMP/conf" || die "could not place the preload lines in $CONF; nothing changed"
if [ "$rb_changed" -eq 1 ]; then
    sed -i '/<service .*name="jciCARPLAY"/ s/reset_board="yes"/reset_board="no"/' "$TMP/conf"
fi
if [ "$nrb_changed" -eq 1 ]; then
    sed -i '/<service .*name="jcinavi"/ s/reset_board="yes"/reset_board="no"/' "$TMP/conf"
fi
if [ "$nrb_restore" -eq 1 ]; then
    sed -i '/<service .*name="jcinavi"/ s/reset_board="no"/reset_board="yes"/' "$TMP/conf"
    nrb_rec=0
fi
[ "$arb_changed" -eq 1 ] && sed -i '/<service .*name="jciAAPA"/ s/reset_board="yes"/reset_board="no"/' "$TMP/conf"
[ "$asrb_changed" -eq 1 ] && sed -i '/<service .*name="aap_service"/ s/reset_board="yes"/reset_board="no"/' "$TMP/conf"
if [ "$arb_restore" -eq 1 ]; then
    sed -i '/<service .*name="jciAAPA"/ s/reset_board="no"/reset_board="yes"/' "$TMP/conf"
    arb_rec=0
fi
if [ "$asrb_restore" -eq 1 ]; then
    sed -i '/<service .*name="aap_service"/ s/reset_board="no"/reset_board="yes"/' "$TMP/conf"
    asrb_rec=0
fi
# jciUSBMGR: a shim fault must not restart the unit (it would every time a phone is plugged in).
[ "$umrb_changed" -eq 1 ] && sed -i '/<service .*name="jciUSBMGR"/ s/reset_board="yes"/reset_board="no"/' "$TMP/conf"
if [ "$umrb_restore" -eq 1 ]; then
    sed -i '/<service .*name="jciUSBMGR"/ s/reset_board="no"/reset_board="yes"/' "$TMP/conf"
    umrb_rec=0
fi

# Sanity: same lines as before apart from ours, same number of <service> tags,
# exactly one preload of ours per patched service, each inside its block.
before=$(not_ours "$CONF" | grep -vc 'LD_LIBRARY_PATH')
after=$(not_ours "$TMP/conf" | grep -vc 'LD_LIBRARY_PATH')
[ "$before" = "$after" ] || die "sanity: line count changed ($before vs $after); nothing changed"
# (our HiCar service line, if any, is one <service ...>...</service> of its own)
hc_had=$(grep -c "$HC_SVC_DEV" "$CONF")
[ $(($(grep -c '<service ' "$CONF") - hc_had + hc_add)) = "$(grep -c '<service ' "$TMP/conf")" ] || die "sanity: <service> count changed"
[ $(($(grep -c '</service>' "$CONF") - hc_had + hc_add)) = "$(grep -c '</service>' "$TMP/conf")" ] || die "sanity: </service> count changed"
[ "$(grep -c "$HC_SVC_DEV" "$TMP/conf")" = "$hc_add" ] || die "sanity: expected $hc_add resident HiCar service line(s)"
if [ "$hc_add" -eq 1 ]; then
    grep -B1 -F "$HC_SVC_DEV" "$TMP/conf" | head -1 | grep -q '^ *$\|</service>\|-->' || die "sanity: the HiCar service is not between two services"
    grep -A1 -F "$HC_SVC_DEV" "$TMP/conf" | tail -1 | grep -q 'name="start_wifi"' || die "sanity: the HiCar service is not right before start_wifi"
fi
[ "$(grep -c "$SO_DEV" "$TMP/conf")" = 1 ] || die "sanity: expected exactly one preload line"
carplay_block "$TMP/conf" | grep -q "$SO_DEV" || die "sanity: preload line is not inside jciCARPLAY"
[ "$(grep -c "$NAVI_SO_DEV" "$TMP/conf")" = "$navi_add" ] || die "sanity: expected $navi_add speed-limit preload line(s)"
if [ "$navi_add" -eq 1 ]; then
    navi_block "$TMP/conf" | grep -q "$NAVI_SO_DEV" || die "sanity: speed-limit preload is not inside jcinavi"
fi
[ "$(grep -c "$AA_SO_DEV" "$TMP/conf")" = "$aa_add" ] || die "sanity: expected $aa_add Android Auto preload line(s)"
[ "$(grep -c "$AAS_SO_DEV" "$TMP/conf")" = "$aas_add" ] || die "sanity: expected $aas_add aap_service preload line(s)"
if [ "$aa_add" -eq 1 ]; then
    svc_block "$TMP/conf" jciAAPA | grep -q "$AA_SO_DEV" || die "sanity: Android Auto preload is not inside jciAAPA"
fi
if [ "$aas_add" -eq 1 ]; then
    svc_block "$TMP/conf" aap_service | grep -q "$AAS_SO_DEV" || die "sanity: aap_service preload is not inside aap_service"
fi
[ "$(grep -c "$UM_SO_DEV" "$TMP/conf")" = "$um_add" ] || die "sanity: expected $um_add usbmgr preload line(s)"
if [ "$um_add" -eq 1 ]; then
    svc_block "$TMP/conf" jciUSBMGR | grep -q "$UM_SO_DEV" || die "sanity: usbmgr preload is not inside jciUSBMGR"
fi
# Android Auto XMLs: build and check the new copies now, write them after the sm config.
for x in $xml_todo; do
    aa_xml_on "$R/etc/$x" "$TMP/$x" || die "could not edit $x"
    [ "$(aa_xml_state "$TMP/$x")" = ours ] || die "sanity: $x navigation block not as expected after the edit"
    [ $(($(wc -l < "$R/etc/$x") + 1)) = "$(wc -l < "$TMP/$x")" ] || die "sanity: $x line count"
done
for x in $xml_restore; do
    [ "$(aa_xml_state "$R/etc/$x")" = ours ] || continue
    aa_xml_off "$R/etc/$x" "$TMP/$x" || die "could not restore $x"
    [ "$(aa_xml_state "$TMP/$x")" = stock ] || die "sanity: $x not stock after the restore"
done

# --- apply ------------------------------------------------------------------------
remount rw || die "remount rw failed"
mkdir -p "$MOD_DIR" "$BAK_DIR" || die "mkdir $MOD_DIR failed"

for f in "$SM_CONF" "$SM_WCP" "$MASTER" $AA_XML; do
    [ -f "$f" ] || continue
    b="$BAK_DIR/$(basename "$f").orig"
    [ -f "$b" ] || { cp -a "$f" "$b" && log "backup $f -> $b"; } || die "backup of $f failed"
done

cp -f "$HERE/$SO_NAME" "$SO_DST.new" || die "copy shim failed"
[ "$(md5sum "$SO_DST.new" | cut -d' ' -f1)" = "$want" ] || die "copied shim md5 mismatch"
chmod 0644 "$SO_DST.new"
mv -f "$SO_DST.new" "$SO_DST" || die "move shim failed"
if [ "$navi_add" -eq 1 ]; then
    cp -f "$HERE/$NAVI_SO_NAME" "$NAVI_SO_DST.new" || die "copy speed-limit shim failed"
    [ "$(md5sum "$NAVI_SO_DST.new" | cut -d' ' -f1)" = "$navi_want" ] || die "copied speed-limit shim md5 mismatch"
    chmod 0644 "$NAVI_SO_DST.new"
    mv -f "$NAVI_SO_DST.new" "$NAVI_SO_DST" || die "move speed-limit shim failed"
fi
copy_checked() {  # copy_checked <package file> <destination> <md5>
    cp -f "$HERE/$1" "$2.new" || die "copy $1 failed"
    [ "$(md5sum "$2.new" | cut -d' ' -f1)" = "$3" ] || die "copied $1 md5 mismatch"
    chmod 0644 "$2.new"
    mv -f "$2.new" "$2" || die "move $1 failed"
}
if [ "$aa_add" -eq 1 ]; then
    copy_checked "$AA_SO_NAME" "$AA_SO_DST" "$aa_want"
    [ "$aas_add" -eq 1 ] && copy_checked "$AAS_SO_NAME" "$AAS_SO_DST" "$aas_want"
    copy_checked "$AA_CONF_NAME" "$AA_CONF_DST" "$aconf_want"
    # Settings that depend on this unit (the package's file assumes both shims and the known
    # svcjcinavi build): GAL 1.6 needs the aap_service shim; force_street_name reads svcjcinavi
    # at a fixed offset of exactly that build.
    if [ "$aas_add" -eq 0 ]; then
        sed -i 's/^[[:space:]]*use_protocol_v1_6[[:space:]]*=.*/use_protocol_v1_6 = false/' "$AA_CONF_DST"
        log "libpatch.conf: use_protocol_v1_6 = false (no aap_service shim)"
    fi
    if [ "$navi_add" -eq 0 ]; then
        sed -i 's/^[[:space:]]*hud_transport[[:space:]]*=.*/hud_transport = vbs/' "$AA_CONF_DST"
        log "libpatch.conf: hud_transport = vbs (no speed-limit shim in jcinavi)"
    fi
    nav_md5=$(md5sum "$R/jci/navi/svcjcinavi.so" 2>/dev/null | cut -d' ' -f1)
    if [ "$nav_md5" != "$SVCNAVI_MD5" ]; then
        sed -i 's/^[[:space:]]*force_street_name[[:space:]]*=.*/force_street_name = false/' "$AA_CONF_DST"
        log "libpatch.conf: force_street_name = false (svcjcinavi.so md5 ${nav_md5:-missing} is not the known build)"
    fi
fi
[ "$um_add" -eq 1 ] && copy_checked "$UM_SO_NAME" "$UM_SO_DST" "$um_want"
if [ "$hc_add" -eq 1 ]; then   # [14] resident HiCar files (md5 checked above, and again after the copy)
    mkdir -p "$HC_DIR/state" || die "mkdir $HC_DIR failed"
    for f in $HC_FILES; do
        cp -f "$HERE/hicar/$f" "$HC_DIR/$f.new" || die "copy hicar/$f failed"
        [ "$(md5sum "$HC_DIR/$f.new" | cut -d' ' -f1)" = "$(grep " $f\$" "$HERE/hicar/MD5SUMS" | cut -d' ' -f1)" ] || die "copied hicar/$f md5 mismatch"
        chmod 0644 "$HC_DIR/$f.new"
        mv -f "$HC_DIR/$f.new" "$HC_DIR/$f" || die "move hicar/$f failed"
    done
    for f in $HC_EXEC; do chmod 0755 "$HC_DIR/$f"; done
    # the probe stick's pairing record (the phone then reconnects without a PIN); an installed one wins
    if [ ! -s "$HC_DIR/state/hichain.dat" ]; then
        for p in "$HERE/../cphud-hicar-probe/state/hichain.dat" "$HERE/hicar/state/hichain.dat"; do
            [ -s "$p" ] || continue
            cp -f "$p" "$HC_DIR/state/hichain.dat" && chmod 0600 "$HC_DIR/state/hichain.dat" && log "HiCar pairing record taken from $p" && break
        done
    fi
    [ -s "$HC_DIR/state/hichain.dat" ] || log "no HiCar pairing record: the phone pairs with the PIN shown on the display"
fi
sync

# Record what we are about to change before changing it.
{
    echo "version=$(cat "$HERE/VERSION" 2>/dev/null)"
    echo "conf=$CONF"
    echo "ldp_added=$ldp_rec"
    echo "rb_changed=$rb_rec"
    echo "navi_changed=$navi_rec"
    echo "navi_shim=$navi_add"
    echo "navi_rb_changed=$nrb_rec"
    echo "aa_shim=$aa_add"
    echo "aas_shim=$aas_add"
    echo "aa_rb_changed=$arb_rec"
    echo "aas_rb_changed=$asrb_rec"
    echo "um_shim=$um_add"
    echo "um_rb_changed=$umrb_rec"
    echo "hicar=$hc_add"
    echo "region=$(region_get region)"
    echo "steering=$(region_get steering)"
    [ "$aa_add" -eq 1 ] && echo "aa_xml=$(echo $xml_rec)" || echo "aa_xml="
} > "$STATE.new" && mv -f "$STATE.new" "$STATE" || die "write state failed"
sync

cp "$TMP/conf" "$CONF.cphud-new" || die "write $CONF.cphud-new failed"
sync
mv -f "$CONF.cphud-new" "$CONF" || die "replace $CONF failed"
log "$CONF: preload added (LD_LIBRARY_PATH added: $ldp_added, reset_board yes->no: $rb_changed)"
[ "$navi_add" -eq 1 ] && log "$CONF: speed-limit shim preloaded into jcinavi (reset_board yes->no: $nrb_changed)"
[ "$navi_add" -eq 0 ] && [ -f "$NAVI_SO_DST" ] && rm -f "$NAVI_SO_DST" && log "removed the earlier speed-limit shim"
[ "$aa_add" -eq 1 ] && log "$CONF: Android Auto HUD shim preloaded into jciAAPA (reset_board yes->no: $arb_changed)"
[ "$aas_add" -eq 1 ] && log "$CONF: GAL 1.6 shim preloaded into aap_service (reset_board yes->no: $asrb_changed)"
if [ "$aa_add" -eq 0 ]; then
    for f in "$AA_SO_DST" "$AAS_SO_DST" "$AA_CONF_DST"; do [ -f "$f" ] && rm -f "$f" && log "removed the earlier $(basename "$f")"; done
elif [ "$aas_add" -eq 0 ] && [ -f "$AAS_SO_DST" ]; then
    rm -f "$AAS_SO_DST" && log "removed the earlier $AAS_SO_NAME"
fi
[ "$um_add" -eq 1 ] && log "$CONF: HiCar shim preloaded into jciUSBMGR (reset_board yes->no: $umrb_changed)"
[ "$um_add" -eq 0 ] && [ -f "$UM_SO_DST" ] && rm -f "$UM_SO_DST" && log "removed the earlier $UM_SO_NAME"
[ "$hc_add" -eq 1 ] && log "$CONF: resident HiCar service $HC_NAME added (starts $HC_SVC_DEV after stage_wifi)"
if [ "$hc_add" -eq 0 ] && [ -d "$HC_DIR" ]; then   # the pairing record stays (state/)
    for f in $HC_FILES; do rm -f "$HC_DIR/$f"; done
    log "removed the earlier resident HiCar files (pairing record kept in $HC_DIR/state)"
fi

# The other sm config must not carry a stale line of ours.
if [ -f "$OTHER" ] && installed_in "$OTHER"; then
    not_ours "$OTHER" > "$TMP/other" && cp "$TMP/other" "$OTHER.cphud-new" && sync \
        && mv -f "$OTHER.cphud-new" "$OTHER" && log "$OTHER: removed stale preload line"
fi

if [ "$navi_changed" -eq 1 ]; then
    sed 's#<name>NaviSupported</name><value>FALSE</value>#<name>NaviSupported</name><value>TRUE</value>#' \
        "$MASTER" > "$TMP/master" && cp "$TMP/master" "$MASTER.cphud-new" && sync \
        && mv -f "$MASTER.cphud-new" "$MASTER" || die "NaviSupported edit failed (sm config already patched; run uninstall)"
    log "NaviSupported FALSE -> TRUE"
fi

# Android Auto navigation subscription (recorded in $STATE above).
for x in $xml_todo; do
    { cp "$TMP/$x" "$R/etc/$x.cphud-new" && sync && mv -f "$R/etc/$x.cphud-new" "$R/etc/$x"; } \
        || die "$x edit failed (sm config already patched; run uninstall)"
    log "$x: Android Auto navigation subscription on"
done
for x in $xml_restore; do
    [ -f "$TMP/$x" ] || continue
    { cp "$TMP/$x" "$R/etc/$x.cphud-new" && sync && mv -f "$R/etc/$x.cphud-new" "$R/etc/$x"; } \
        && log "$x: navigation subscription back to stock"
done

rm -rf "$TMP"
sync
remount ro 2>/dev/null

echo
log "=== VERIFY ==="
carplay_block "$CONF" | grep -E 'service |LD_PRELOAD|LD_LIBRARY_PATH'
navi_block "$CONF" | grep -E 'service |LD_PRELOAD'
svc_block "$CONF" jciAAPA | grep -E 'service |LD_PRELOAD'
svc_block "$CONF" aap_service | grep -E 'service |LD_PRELOAD'
svc_block "$CONF" jciUSBMGR | grep -E 'service |LD_PRELOAD'
grep -F "$HC_SVC_DEV" "$CONF" | sed 's/^ *//' | cut -c1-120
for x in $AA_XML; do log "$(basename "$x"): navigation subscription $(aa_xml_state "$x")"; done
log "NaviSupported=$(grep -oE '<name>NaviSupported</name><value>[A-Z]+' "$MASTER" | grep -oE '[A-Z]+$')"
log "DONE. The unit restarts to load the shims. Then re-pair the iPhone for CarPlay (Android Auto: reconnect the phone)."
