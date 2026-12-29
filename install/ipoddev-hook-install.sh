#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Install the passive iAP2 capture shim into the devicemanager service.
# Run as root on the CMU from a folder containing:
#   libpatch-ipoddev_full_auth.so
#   ipoddev-hook-uninstall.sh
#   SHA256SUMS or MD5SUMS (optional but checked when present)
#
# The script:
#   1. copies the shim to /data_persist/iap2-hook/
#   2. backs up each service-manager config it changes
#   3. adds exactly one LD_PRELOAD environ_var inside <service name="devicemanager">
#   4. sets that service's reset_board from "yes" to "no" (recorded, undone
#      by the uninstaller), so a fault cannot reboot-loop the unit
#   5. leaves all other services and XML untouched
#
# A reboot is required. Logs go to /data_persist/iap2-hook/logs/.

set -u

HERE=$(cd "$(dirname "$0")" 2>/dev/null && pwd)
R=${CMU_ROOT:-}
SO_NAME=libpatch-ipoddev_full_auth.so
MOD_DIR=$R/data_persist/iap2-hook
BAK_DIR=$MOD_DIR/backup
STATE=$MOD_DIR/install.state
SO_DST=$MOD_DIR/$SO_NAME
SO_DEV=/data_persist/iap2-hook/$SO_NAME
SM_CONF=$R/jci/sm/sm.conf
SM_WCP=$R/jci/sm/sm_WCP.conf
PRELOAD_ENV="<environ_var env_name=\"LD_PRELOAD\" env_value=\"$SO_DEV\"/>"
INDENT='            '

say() { echo "[ipoddev-hook] $*"; }
die() { echo "[ipoddev-hook] ERROR: $*" >&2; exit 1; }

[ -f "$HERE/$SO_NAME" ] || die "missing $HERE/$SO_NAME"
[ -n "$R" ] || [ "$(id -u 2>/dev/null || echo 1)" = 0 ] ||
    die "run as root on the CMU"
[ -f "$SM_CONF" ] || die "not a Mazda CMU: $SM_CONF missing"

if [ -f "$HERE/SHA256SUMS" ]; then
    want=$(awk -v n="$SO_NAME" '
        { name=$2; sub(/^\*/, "", name); if (name == n) print $1 }
    ' "$HERE/SHA256SUMS")
    [ -n "$want" ] || die "$SO_NAME is absent from SHA256SUMS"
    got=$(sha256sum "$HERE/$SO_NAME" | cut -d' ' -f1)
    [ "$got" = "$want" ] || die "$SO_NAME SHA-256 mismatch"
elif [ -f "$HERE/MD5SUMS" ]; then
    want=$(awk -v n="$SO_NAME" '
        { name=$2; sub(/^\*/, "", name); if (name == n) print $1 }
    ' "$HERE/MD5SUMS")
    [ -n "$want" ] || die "$SO_NAME is absent from MD5SUMS"
    got=$(md5sum "$HERE/$SO_NAME" | cut -d' ' -f1)
    [ "$got" = "$want" ] || die "$SO_NAME MD5 mismatch"
fi

remount() {
    [ -n "$R" ] || [ "${CPHUD_SIM:-0}" = 1 ] && return 0
    mount -o remount,"$1" / >/dev/null 2>&1 || return 1
}

remount rw || die "cannot remount / read-write"
mkdir -p "$MOD_DIR" "$BAK_DIR" || die "cannot create $MOD_DIR"
sync

TMP=${TMPDIR:-/tmp}/ipoddev-hook.$$
mkdir -p "$TMP" || die "cannot create $TMP"
trap 'rm -rf "$TMP"; [ -n "$R" ] || mount -o remount,ro / >/dev/null 2>&1' EXIT HUP INT TERM

service_block() {
    awk '
        /<service / && /name="devicemanager"/ { inside=1 }
        inside { print }
        inside && /<\/service>/ { exit }
    ' "$1"
}

# Do not create a second LD_PRELOAD environment entry if another mod already
# owns that variable in this service. Duplicate env vars have undefined
# last-writer behaviour in several posix_spawn implementations.
for conf in "$SM_CONF" "$SM_WCP"; do
    [ -f "$conf" ] || continue
    block=$(service_block "$conf")
    [ -n "$block" ] || continue
    if printf '%s\n' "$block" | grep -q 'env_name="LD_PRELOAD"' &&
       ! printf '%s\n' "$block" | grep -q -F "$PRELOAD_ENV"; then
        die "$conf already has a different LD_PRELOAD inside devicemanager; combine the .so paths into one env_value before installing"
    fi
done

patched=0
for conf in "$SM_CONF" "$SM_WCP"; do
    [ -f "$conf" ] || continue
    grep -q 'name="devicemanager"' "$conf" || continue

    services_before=$(grep -c '<service ' "$conf")
    services_after_close=$(grep -c '</service>' "$conf")
    cp "$conf" "$TMP/$(basename "$conf").clean"
    clean=$TMP/$(basename "$conf").clean
    out=$TMP/$(basename "$conf").new

    # Idempotence: remove only this exact line before re-inserting it.
    grep -v -F "$PRELOAD_ENV" "$clean" > "$TMP/removed" || :
    awk -v ins="$INDENT$PRELOAD_ENV" '
        {
            print
            if ($0 ~ /<service / && $0 ~ /name="devicemanager"/) {
                print ins
                inserted++
            }
        }
        END {
            if (inserted != 1) exit 3
        }
    ' "$TMP/removed" > "$TMP/placed" || die "could not place LD_PRELOAD in $conf"

    # [AU] devicemanager ships with reset_board="yes": if it (or the hook in its
    # ipoddev child) dies, the whole unit reboots, which with a dead touch screen
    # could become a reboot loop. Set it to "no" for as long as the hook is in.
    # The marker file remembers that WE changed it (kept across re-installs), so
    # uninstall puts back "yes" only then.
    rb_mark=$MOD_DIR/reset_board_changed.$(basename "$conf")
    sed '/<service .*name="devicemanager"/ s/reset_board="yes"/reset_board="no"/' \
        "$TMP/placed" > "$out" || die "could not set reset_board in $conf"
    if ! cmp -s "$TMP/placed" "$out"; then
        echo "$conf" > "$rb_mark" || die "cannot write $rb_mark"
        say "$conf: devicemanager reset_board yes -> no"
    fi

    [ "$(grep -c '<service ' "$out")" = "$services_before" ] ||
        die "sanity: service count changed in $conf"
    [ "$(grep -c '</service>' "$out")" = "$services_after_close" ] ||
        die "sanity: closing-tag count changed in $conf"
    [ "$(grep -c -F "$PRELOAD_ENV" "$out")" = 1 ] ||
        die "sanity: expected one devicemanager LD_PRELOAD in $conf"
    [ "$(grep -v -F "$PRELOAD_ENV" "$clean" | wc -l)" = \
      "$(grep -v -F "$PRELOAD_ENV" "$out" | wc -l)" ] ||
        die "sanity: unrelated line count changed in $conf"

    backup=$BAK_DIR/$(basename "$conf").orig
    [ -f "$backup" ] || cp -p "$conf" "$backup" || die "backup failed: $conf"
    cp "$out" "$conf.ipoddev-new" || die "write failed: $conf.ipoddev-new"
    sync
    mv -f "$conf.ipoddev-new" "$conf" || die "replace failed: $conf"
    say "$conf: devicemanager LD_PRELOAD installed"
    patched=$((patched + 1))
done

[ "$patched" -gt 0 ] || die "no devicemanager service found in sm.conf/sm_WCP.conf"

cp "$HERE/$SO_NAME" "$SO_DST.new" || die "copy shim failed"
chmod 0644 "$SO_DST.new" || die "chmod shim failed"
mv -f "$SO_DST.new" "$SO_DST" || die "publish shim failed"

{
    echo "version=$(cat "$HERE/VERSION" 2>/dev/null)"
    echo "preload=$SO_DEV"
    echo "configs_patched=$patched"
    echo "installed_at=$(date 2>/dev/null)"
} > "$STATE.new" || die "write state failed"
mv -f "$STATE.new" "$STATE" || die "publish state failed"

sync
say "installed $SO_DST"
say "logs: /data_persist/iap2-hook/logs/"
say "reboot to reload devicemanager and its ipoddev_full_auth child"
