#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Shared settings and READ-ONLY checks for the Australian CarPlay HUD package.
# Sourced by probe.sh, install.sh and uninstall.sh. Nothing in this file writes
# to the head unit.

TAG="[cphud-au]"
# CPHUD_TEST_ROOT is only set by the offline test (au/test/run.sh) to point
# every path at a fake unit; on the car it is empty and paths are absolute.
R=${CPHUD_TEST_ROOT:-}
SO_NAME=libpatch-blmjcicarplay.so
SO_DEV=/data_persist/cphud-au/$SO_NAME   # the path written into sm.conf
MOD_DIR=$R/data_persist/cphud-au
BAK_DIR=$MOD_DIR/backup
STATE=$MOD_DIR/state
SO_DST=$R$SO_DEV
# Speed-limit sign: the svcjcinavi merge shim (upstream patches/svcjcinavi), preloaded into the
# OEM navigation service so the CarPlay shim can paint the OEM nav's own limit (hud_share).
NAVI_SO_NAME=libpatch-svcjcinavi.so
NAVI_SO_DEV=/data_persist/cphud-au/$NAVI_SO_NAME
NAVI_SO_DST=$R$NAVI_SO_DEV
# [0.3.5] Android Auto: the upstream oem-aa-mod shims. blmjciaapa (jciAAPA) sends AA guidance to
# svcjcinavi for the HUD; aap_service (GAL 1.6: lanes, richer maneuvers) is optional. Both read
# libpatch.conf from their own folder.
AA_SO_NAME=libpatch-blmjciaapa.so
AA_SO_DEV=/data_persist/cphud-au/$AA_SO_NAME
AA_SO_DST=$R$AA_SO_DEV
AAS_SO_NAME=libpatch-aap_service.so
AAS_SO_DEV=/data_persist/cphud-au/$AAS_SO_NAME
AAS_SO_DST=$R$AAS_SO_DEV
# [0.3.9] HiCar: the usbmgr shim keeps Huawei / Honor phones out of Android accessory mode
# (mazda/patches/svcjciusbmgr), so a HiCar phone can stay a USB network device. Optional.
UM_SO_NAME=libpatch-svcjciusbmgr.so
UM_SO_DEV=/data_persist/cphud-au/$UM_SO_NAME
UM_SO_DST=$R$UM_SO_DEV
# [14] resident HiCar: a "process" service, started after stage_wifi, runs the daemon from its own
# folder (au/usb/cphud-hicar); one line in the sm config, marked by its path. Optional.
HC_NAME=cphud_hicar
HC_DIR_DEV=/data_persist/cphud-hicar
HC_DIR=$R$HC_DIR_DEV
HC_SVC_DEV=$HC_DIR_DEV/hicard.sh
# [14.7] the same line carries a second service, cphud_hicar_gui (guimount.sh, no dependency: it
# runs before Opera and mounts the HiCar button into the home screen). One line, so every line count
# and the uninstaller (drops lines with the folder path) stay as they were.
HC_GUI_NAME=cphud_hicar_gui
HC_GUI_DEV=$HC_DIR_DEV/guimount.sh
HC_LINE="        <service type=\"process\" name=\"$HC_NAME\" path=\"$HC_SVC_DEV\" autorun=\"yes\" retry_count=\"0\" exit_allowed=\"yes\" started_after_exit_allowed=\"yes\" reset_board=\"no\" args=\"\"><dependency type=\"service\" value=\"stage_wifi\"/></service><service type=\"process\" name=\"$HC_GUI_NAME\" path=\"$HC_GUI_DEV\" autorun=\"yes\" retry_count=\"0\" exit_allowed=\"yes\" started_after_exit_allowed=\"yes\" reset_board=\"no\" args=\"\"/>"
HC_FILES="hicard.sh say.sh hicar.conf hicar-probe hicar-view libdlgfont.so guimount.sh hicar-button.js carlife-probe carlife.conf"
HC_EXEC="hicard.sh say.sh hicar-probe hicar-view guimount.sh carlife-probe"
AA_CONF_NAME=libpatch.conf
AA_CONF_DST=$R/data_persist/cphud-au/$AA_CONF_NAME
AA_XML="$R/etc/aap_system_attributes.xml $R/etc/aap_system_attributes_UCP.xml"
# svcjcinavi.so of FW 74.00.324A (NA, EU and this car's ADR build are byte-identical): the merge
# shim's force_street_name reads an OEM buffer at a fixed offset of exactly this build.
SVCNAVI_MD5=100adcd8b110d4d79afe2dc5e3e769b1
# The AA shims reach OEM internals at fixed file offsets of exactly these builds (74.00.324A;
# the ADR and EU update packages carry byte-identical copies, checked 2026-11-16). Any other
# build: the AA shims are not installed. (CPHUD_AAPA_MD5 / CPHUD_AAPSVC_MD5: offline test only.)
AAPA_MD5=${CPHUD_AAPA_MD5:-486628ae7b5be7c80527968a0b85ae38}      # /jci/aapa/blmjciaapa.so
AAPSVC_MD5=${CPHUD_AAPSVC_MD5:-964e9af092d8ef2d0eddcd881b26c0e2}  # /usr/bin/aap_service
# The usbmgr shim only interposes libusb_control_transfer (no offsets), but it goes into a service
# whose fault restarts the unit, so it too is installed on the known build only.
USBMGR_MD5=${CPHUD_USBMGR_MD5:-413a2569b6528d11a00eb8773a60de80}  # /jci/usbmgr/svcjciusbmgr.so
SM_CONF=$R/jci/sm/sm.conf
SM_WCP=$R/jci/sm/sm_WCP.conf
MASTER=$R/etc/devmgr_config_master.xml
VERSION_INI=$R/jci/version.ini
BOARD_SCRIPT=$R/jci/scripts/get_board_type.sh
WANT_VER=74.00.324
LDP_LINE_VALUE=/jci/lib:/usr/lib

log()  { echo "$TAG $*"; }

# GPS recording switch: cphud-au/gps = 1 (CPHUD_GPS overrides). Prints 1 or 0.
gps_setting() {
    _g=${CPHUD_GPS:-$(tr -cd '0-9' 2>/dev/null < "$HERE/gps")}   # 2> first: busybox reports a failed < otherwise
    [ "$_g" = 1 ] && echo 1 || echo 0
}

# Filter for smdb-read listings ("name (type, size): value"). Unless GPS
# recording is on, the value of every field named *Latitude* / *Longitude*
# (LatitudeByGPS, LongitudeByGPS_Start ...: the vehicle-data tables keep the
# current position and the trip's start) is replaced by "hidden".
smdb_hide_position() {  # smdb_hide_position <1|0>
    if [ "$1" = 1 ]; then cat; return 0; fi
    awk '{
        if (match($0, / \([a-z]+, [0-9]+\): ?/) && substr($0, 1, RSTART - 1) ~ /[Ll]atitude|[Ll]ongitude/)
            print substr($0, 1, RSTART + RLENGTH - 1) "hidden"
        else print
    }'
}

remount() {  # remount / rw|ro ; a no-op in the offline test and the simulator
    [ -n "$R" ] && return 0
    [ -n "${CPHUD_SIM:-}" ] && return 0   # au/sim: / is a writable copy, remount is not allowed
    mount -o remount,"$1" /
}

# Result counters for check_* helpers.
N_FAIL=0
N_WARN=0
pass() { echo "PASS  $*"; }
warn() { echo "WARN  $*"; N_WARN=$((N_WARN + 1)); }
fail() { echo "FAIL  $*"; N_FAIL=$((N_FAIL + 1)); }

fw_version() { grep '^JCI_SW_VER=' "$VERSION_INI" 2>/dev/null | cut -d'"' -f2; }
fw_flavor()  { grep '^JCI_SW_FLAVOR=' "$VERSION_INI" 2>/dev/null | cut -d'"' -f2; }

# [0.3.14] Region. The stick maker writes cphud-au/region (key=value lines: region = au|eu|uk|na,
# steering = rhd|lhd, traffic = left|right, units = metric|imperial|uk). A stick without the file is
# the AU stick of before: nothing in it changes. The firmware flavor says which package the unit
# runs (cmu150_ADR, _EU, _NA; the three carry byte-identical patch targets, checked 2026-12-23).
region_get() { sed -n "s/^$1=//p" "$HERE/region" 2>/dev/null | tail -1 | tr -d '\r '; }
flavor_region() { case "$1" in cmu150_ADR) echo au ;; cmu150_EU) echo eu ;; cmu150_NA) echo na ;; esac; }
# The factory default of the unit's own steering setting (LhdRhd: 1 = left-hand drive, 2 = right-hand
# drive; read from the settings file, not from the running unit). Prints lhd, rhd or nothing.
factory_steering() {
    case $(sed -n 's/.*key="LhdRhd"[^>]*value="\([0-9]*\)".*/\1/p' \
        "$R/jci/settings/configurations/blm_settings-system.xml" 2>/dev/null | head -1) in
        1) echo lhd ;; 2) echo rhd ;;
    esac
}

# Which sm config the unit boots (same probe as /usr/bin/autostart).
# Sets CONF, OTHER, BOARD_TYPE. Runs the board probe once per script: it reads
# GPIOs and sleeps 1 s per retry when they are unreadable.
pick_conf() {
    [ -n "${_PICKED:-}" ] && return 0
    _PICKED=1
    BOARD_TYPE=""
    if [ -x "$BOARD_SCRIPT" ]; then
        "$BOARD_SCRIPT" >/dev/null 2>&1
        BOARD_TYPE=$?
    fi
    if [ "$BOARD_TYPE" = "2" ] && [ -f "$SM_WCP" ]; then
        CONF=$SM_WCP; OTHER=$SM_CONF
    else
        CONF=$SM_CONF; OTHER=$SM_WCP
    fi
}

# Print the jciCARPLAY <service> block of $1 (opening line to </service>).
carplay_block() {
    awk '/<service / && /name="jciCARPLAY"/ { f = 1 } f { print } f && /<\/service>/ { exit }' "$1"
}

# The opening <service ...> line of jciCARPLAY in $1.
carplay_open_line() {
    grep '<service ' "$1" | grep 'name="jciCARPLAY"'
}

# The jcinavi (OEM navigation) <service> block / opening line of $1.
navi_block() {
    awk '/<service / && /name="jcinavi"/ { f = 1 } f { print } f && /<\/service>/ { exit }' "$1"
}
navi_open_line() {
    grep '<service ' "$1" | grep 'name="jcinavi"'
}

# Generic <service> block / opening line by service name: svc_block <conf> <name>.
svc_block() {
    awk -v n="name=\"$2\"" '/<service / && index($0, n) { f = 1 } f { print } f && /<\/service>/ { exit }' "$1"
}
svc_open_line() {
    grep '<service ' "$1" | grep "name=\"$2\""
}

# Can our shim <so_dev> be preloaded into service <name> (which must run <path>) in conf <conf>?
# svc_ok <conf> <name> <path> <so_dev>: 0 if so, else prints the reason and returns 1.
svc_ok() {
    n=$(svc_open_line "$1" "$2" | wc -l)
    [ "$n" -eq 1 ] || { echo "no single $2 <service> line in $1 (found $n)"; return 1; }
    ol=$(svc_open_line "$1" "$2" | sed 's/[[:space:]]*$//')
    case "$ol" in *">") ;; *) echo "$2 <service> tag spans several lines"; return 1 ;; esac
    case "$ol" in *"path=\"$3\""*) ;; *) echo "$2 does not run $3"; return 1 ;; esac
    f=$(svc_block "$1" "$2" | grep 'env_name="LD_PRELOAD"' | grep -v "$4")
    [ -z "$f" ] || { echo "$2 already has another LD_PRELOAD (another mod): $f"; return 1; }
    return 0
}
# known_build <file> <md5>: 0 if the OEM file is exactly that build, else prints why.
known_build() {
    _m=$(md5sum "$R$1" 2>/dev/null | cut -d' ' -f1)
    [ "$_m" = "$2" ] && return 0
    echo "$1 is not the known 74.00.324A build (md5 ${_m:-missing})"
    return 1
}
aa_ok()  { svc_ok "$1" jciAAPA /jci/aapa/blmjciaapa.so "$AA_SO_DEV" && known_build /jci/aapa/blmjciaapa.so "$AAPA_MD5"; }
aas_ok() { svc_ok "$1" aap_service /usr/bin/aap_service "$AAS_SO_DEV" && known_build /usr/bin/aap_service "$AAPSVC_MD5"; }
um_ok()  { svc_ok "$1" jciUSBMGR /jci/usbmgr/svcjciusbmgr.so "$UM_SO_DEV" && known_build /jci/usbmgr/svcjciusbmgr.so "$USBMGR_MD5"; }

# Android Auto navigation subscription in an aap_system_attributes*.xml: the stock file says
#   <navigation> / <subscribe>FALSE</subscribe> / </navigation>
# and the HUD needs TRUE plus <cluster_type>ENUM</cluster_type> (upstream resources/). Only these
# two lines change; the rest of the file (certificates, video, keys) stays as the unit has it.
# aa_xml_state <file>: prints stock | ours | other | missing
aa_xml_state() {
    [ -f "$1" ] || { echo missing; return; }
    awk '
        /<navigation>/ { inb = 1; next }
        inb && /<\/navigation>/ { inb = 0; next }
        inb && /<subscribe>FALSE<\/subscribe>/ { f++ }
        inb && /<subscribe>TRUE<\/subscribe>/ { t++ }
        inb && /<cluster_type>ENUM<\/cluster_type>/ { c++ }
        END { if (f == 1 && t == 0 && c == 0) print "stock"; else if (t == 1 && c == 1 && f == 0) print "ours"; else print "other" }
    ' "$1"
}
# aa_xml_on <in> <out> / aa_xml_off <in> <out>: write the subscribed / stock version.
aa_xml_on() {
    awk '
        /<navigation>/ { inb = 1; print; next }
        inb && /<\/navigation>/ { inb = 0; print; next }
        inb && /<subscribe>FALSE<\/subscribe>/ {
            ind = $0; sub(/<.*/, "", ind)
            sub(/FALSE/, "TRUE"); print; print ind "<cluster_type>ENUM</cluster_type>"; next
        }
        { print }
    ' "$1" > "$2"
}
aa_xml_off() {
    awk '
        /<navigation>/ { inb = 1; print; next }
        inb && /<\/navigation>/ { inb = 0; print; next }
        inb && /<cluster_type>ENUM<\/cluster_type>/ { next }
        inb && /<subscribe>TRUE<\/subscribe>/ { sub(/TRUE/, "FALSE"); print; next }
        { print }
    ' "$1" > "$2"
}

# Can the speed-limit shim be preloaded into jcinavi in conf $1? Returns 0 if
# so; otherwise prints the reason and returns 1. Never fatal for the install:
# without it the HUD shows arrow, distance and street, just no speed sign.
navi_ok() {
    n=$(navi_open_line "$1" | wc -l)
    [ "$n" -eq 1 ] || { echo "no single jcinavi <service> line in $1 (found $n; navigation SD card?)"; return 1; }
    ol=$(navi_open_line "$1" | sed 's/[[:space:]]*$//')
    case "$ol" in *">") ;; *) echo "jcinavi <service> tag spans several lines"; return 1 ;; esac
    case "$ol" in *'path="/jci/navi/svcjcinavi.so"'*) ;; *) echo "jcinavi does not run /jci/navi/svcjcinavi.so"; return 1 ;; esac
    f=$(navi_block "$1" | grep 'env_name="LD_PRELOAD"' | grep -v "$NAVI_SO_DEV")
    [ -z "$f" ] || { echo "jcinavi already has another LD_PRELOAD (another mod): $f"; return 1; }
    return 0
}

# Region of the stick against the unit (report only: a wrong region changes nothing but the units
# and the traffic side of CarLife / HiCar guidance, so it is a WARN, never a FAIL).
region_check() {
    _fl=$(fw_flavor); _fr=$(flavor_region "$_fl")
    _sr=$(region_get region); _ss=$(region_get steering); _fs=$(factory_steering)
    [ -n "$_sr" ] || { [ -z "$_fr" ] || pass "region $_fr (unit $_fl; stick has no region file: AU defaults)"; return 0; }
    _eu=$_sr; [ "$_eu" = uk ] && _eu=eu
    if [ -z "$_fr" ]; then
        warn "unit flavor '${_fl:-unknown}' is not one of cmu150_ADR / _EU / _NA (stick region: $_sr)"
    elif [ "$_eu" != "$_fr" ]; then
        warn "stick is for region $_sr but this unit is $_fl ($_fr): units and traffic side follow the stick"
    else
        pass "region $_sr: steering $_ss, $(region_get traffic) traffic, $(region_get units) units (unit $_fl)"
    fi
    if [ -n "$_fs" ] && [ -n "$_ss" ] && [ "$_fs" != "$_ss" ]; then
        case "$_sr" in
            uk) pass "steering: stick $_ss, unit factory default $_fs (normal for a UK / Ireland car)" ;;
            *)  warn "steering: stick $_ss, but the unit's factory default is $_fs" ;;
        esac
    fi
    return 0
}

# Read-only compatibility checks. Prints PASS/WARN/FAIL lines and leaves
# N_FAIL / N_WARN set. Used by probe.sh (report only) and install.sh (gate).
preflight() {
    N_FAIL=0; N_WARN=0

    [ -f "$SM_CONF" ] && pass "Mazda CMU (sm.conf present)" || fail "not a Mazda CMU: /jci/sm/sm.conf missing"

    v=$(fw_version)
    case "$v" in
        *"$WANT_VER"*) pass "firmware $v ($(fw_flavor))" ;;
        "") fail "cannot read firmware version from /jci/version.ini" ;;
        *) fail "firmware $v: this package is only for $WANT_VER" ;;
    esac
    region_check

    pick_conf
    pass "active sm config: $CONF (get_board_type.sh=${BOARD_TYPE:-n/a})"
    [ -f "$CONF" ] || { fail "$CONF missing"; return; }

    n=$(carplay_open_line "$CONF" | wc -l)
    if [ "$n" -ne 1 ]; then
        fail "expected one jciCARPLAY <service> line in $CONF, found $n"
    else
        ol=$(carplay_open_line "$CONF" | sed 's/[[:space:]]*$//')
        case "$ol" in
            *">") pass "jciCARPLAY <service> tag is on one line" ;;
            *) fail "jciCARPLAY <service> tag spans several lines; the installer cannot edit it safely" ;;
        esac
        case "$ol" in
            *'path="'*blmjcicarplay.so'"'*) pass "jciCARPLAY runs blmjcicarplay.so" ;;
            *) warn "jciCARPLAY path is not blmjcicarplay.so: $(echo "$ol" | grep -oE 'path="[^"]*"')" ;;
        esac
    fi

    foreign=$(carplay_block "$CONF" | grep 'env_name="LD_PRELOAD"' | grep -v "$SO_DEV")
    if [ -n "$foreign" ]; then
        fail "jciCARPLAY already has another LD_PRELOAD (another HUD mod?): $foreign"
    else
        pass "no other LD_PRELOAD on jciCARPLAY"
    fi
    if why=$(navi_ok "$CONF"); then
        pass "jcinavi can take the speed-limit shim (OEM navigation)"
    else
        warn "speed-limit sign not available: $why (arrow, distance and street still work)"
    fi
    # [0.3.5] Android Auto HUD: optional, never a reason to refuse the CarPlay install.
    if why=$(aa_ok "$CONF"); then
        pass "jciAAPA can take the Android Auto HUD shim"
        if why=$(aas_ok "$CONF"); then
            pass "aap_service can take the GAL 1.6 shim (Android Auto lanes)"
        else
            warn "Android Auto lanes not available: $why (arrows and distance still work)"
        fi
    else
        warn "Android Auto HUD not available: $why (CarPlay is not affected)"
    fi
    # [0.3.9] HiCar usbmgr shim: optional too.
    if why=$(um_ok "$CONF"); then
        pass "jciUSBMGR can take the HiCar shim (no Android accessory switch for Huawei / Honor)"
    else
        warn "HiCar usbmgr shim not available: $why (CarPlay and Android Auto are not affected)"
    fi
    for x in $AA_XML; do
        case $(aa_xml_state "$x") in
            stock) pass "$(basename "$x"): navigation subscription stock (install turns it on)" ;;
            ours)  pass "$(basename "$x"): navigation subscription on" ;;
            missing) warn "$(basename "$x") missing (Android Auto may send no HUD guidance)" ;;
            *) warn "$(basename "$x"): navigation block not as expected; left alone" ;;
        esac
    done
    for c in "$SM_CONF" "$SM_WCP"; do
        [ -f "$c" ] || continue
        k=$(grep -c 'libpatch-' "$c")
        # the bundled iAP2 capture hook (/data_persist/iap2-hook/) is ours too
        o=$(grep 'libpatch-' "$c" | grep -v "/data_persist/cphud-au/" | grep -vc "/data_persist/iap2-hook/")
        grep -q "/data_persist/iap2-hook/libpatch-ipoddev_full_auth.so" "$c" && pass "$c: iAP2 capture hook preloaded into devicemanager"
        [ "$o" -gt 0 ] && warn "$c has $o libpatch line(s) from other mods (left alone)"
        [ "$k" -gt 0 ] && [ "$o" -eq 0 ] && pass "$c: only this package's preload lines present"
    done

    if [ ! -f "$MASTER" ]; then
        fail "$MASTER missing"
    elif grep -q '<name>NaviSupported</name><value>\(TRUE\|FALSE\)</value>' "$MASTER"; then
        pass "NaviSupported entry present ($(grep -oE '<name>NaviSupported</name><value>[A-Z]+' "$MASTER" | grep -oE '[A-Z]+$'))"
    else
        fail "no NaviSupported entry in $MASTER (CarPlay would not send guidance)"
    fi

    # OEM libraries and the symbols the shim resolves at runtime.
    check_syms "$R/usr/lib/libdevmgr_interface.so" eDevMgrRegisterProcess eDevMgriPodStartNaviRouteGuidenceUpdates \
        eDevMgriPodStartCallStateUpdates eDevMgriPodStartCommunicationUpdates eDevMgriPodSendLocationInformation
    check_syms "$(find_lib libjcidbus.so)" JCIDBUS_conn_create JCIDBUS_conn_connect JCIDBUS_worker_start
    check_syms "$(find_lib libjcivbsnaviclient.so)" VBS_NAVI_SetHUDDisplayMsgReq VBS_NAVI_TMC_SetHUD_Display_Msg2
    [ -f "$R/jci/lib/libjcicarplay_client.so" ] && pass "libjcicarplay_client.so present" \
        || warn "/jci/lib/libjcicarplay_client.so not found"
    [ -x "$R/usr/bin/ipoddev_full_auth" ] && pass "ipoddev_full_auth present (iAP2 producer)" \
        || warn "/usr/bin/ipoddev_full_auth not found"

    df_kb=$(df -k "$R/data_persist" 2>/dev/null | awk 'NR==2 { print $4 }')
    if [ -n "$df_kb" ] && [ "$df_kb" -gt 2048 ]; then
        pass "/data_persist free: ${df_kb} KB"
    else
        fail "/data_persist free space too low or unknown (${df_kb:-?} KB)"
    fi
}

find_lib() {
    for d in "$R/jci/lib" "$R/usr/lib" "$R/lib"; do
        [ -f "$d/$1" ] && { echo "$d/$1"; return; }
    done
}

# check_syms <lib> <symbol>... : symbol names must appear in the library.
check_syms() {
    lib=$1; shift
    if [ -z "$lib" ] || [ ! -f "$lib" ]; then
        fail "library missing for symbols: $*"
        return
    fi
    missing=""
    for s in "$@"; do
        grep -q "$s" "$lib" 2>/dev/null || missing="$missing $s"
    done
    [ -z "$missing" ] && pass "$(basename "$lib"): $# symbol(s) found" \
        || fail "$(basename "$lib") lacks:$missing"
}

# Is this package installed in conf $1?
installed_in() { grep -q -e "$SO_DEV" -e "$NAVI_SO_DEV" -e "$AA_SO_DEV" -e "$AAS_SO_DEV" -e "$UM_SO_DEV" -e "$HC_SVC_DEV" "$1" 2>/dev/null; }
# Lines of a file (or stdin) without any preload line of ours.
not_ours() { grep -v -e "$SO_DEV" -e "$NAVI_SO_DEV" -e "$AA_SO_DEV" -e "$AAS_SO_DEV" -e "$UM_SO_DEV" -e "$HC_SVC_DEV" "$@"; }

state_get() { [ -f "$STATE" ] && grep "^$1=" "$STATE" | tail -1 | cut -d= -f2-; }
