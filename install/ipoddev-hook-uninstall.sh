#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Remove only the LD_PRELOAD line installed for libpatch-ipoddev_full_auth.so.
# Other LD_PRELOAD entries, unrelated service-manager edits and capture logs are
# preserved. Use `ipoddev-hook-uninstall.sh --purge` to delete logs as well.

set -u

R=${CMU_ROOT:-}
SO_NAME=libpatch-ipoddev_full_auth.so
MOD_DIR=$R/data_persist/iap2-hook
SO_DST=$MOD_DIR/$SO_NAME
SO_DEV=/data_persist/iap2-hook/$SO_NAME
SM_CONF=$R/jci/sm/sm.conf
SM_WCP=$R/jci/sm/sm_WCP.conf
PRELOAD_ENV="<environ_var env_name=\"LD_PRELOAD\" env_value=\"$SO_DEV\"/>"
PURGE=0
[ "${1:-}" = --purge ] && PURGE=1

say() { echo "[ipoddev-hook] $*"; }
die() { echo "[ipoddev-hook] ERROR: $*" >&2; exit 1; }

[ -n "$R" ] || [ "$(id -u 2>/dev/null || echo 1)" = 0 ] ||
    die "run as root on the CMU"

remount() {
    [ -n "$R" ] || [ "${CPHUD_SIM:-0}" = 1 ] && return 0
    mount -o remount,"$1" / >/dev/null 2>&1 || return 1
}

remount rw || die "cannot remount / read-write"
TMP=${TMPDIR:-/tmp}/ipoddev-hook-uninstall.$$
mkdir -p "$TMP" || die "cannot create $TMP"
trap 'rm -rf "$TMP"; [ -n "$R" ] || mount -o remount,ro / >/dev/null 2>&1' EXIT HUP INT TERM

removed=0
for conf in "$SM_CONF" "$SM_WCP"; do
    [ -f "$conf" ] || continue
    rb_mark=$MOD_DIR/reset_board_changed.$(basename "$conf")
    if grep -q -F "$PRELOAD_ENV" "$conf" || [ -f "$rb_mark" ]; then
        grep -v -F "$PRELOAD_ENV" "$conf" > "$TMP/stripped" || :
        # [AU] put back reset_board="yes" only if the installer changed it
        if [ -f "$rb_mark" ]; then
            sed '/<service .*name="devicemanager"/ s/reset_board="no"/reset_board="yes"/' \
                "$TMP/stripped" > "$TMP/out" || die "could not restore reset_board in $conf"
            say "$conf: devicemanager reset_board no -> yes"
        else
            cp "$TMP/stripped" "$TMP/out" || die "could not rewrite $conf"
        fi
        [ "$(grep -c '<service ' "$conf")" = "$(grep -c '<service ' "$TMP/out")" ] ||
            die "sanity: service count changed in $conf"
        [ "$(grep -c '</service>' "$conf")" = "$(grep -c '</service>' "$TMP/out")" ] ||
            die "sanity: closing-tag count changed in $conf"
        cp "$TMP/out" "$conf.ipoddev-new" || die "write failed: $conf"
        sync
        mv -f "$conf.ipoddev-new" "$conf" || die "replace failed: $conf"
        rm -f "$rb_mark"
        say "$conf: devicemanager LD_PRELOAD removed"
        removed=$((removed + 1))
    fi
done

rm -f "$SO_DST" "$MOD_DIR/install.state"
# [AU] A shim in use stays mapped after the unlink; the reboot frees it.
if [ "$PURGE" = 1 ]; then
    rm -rf "$MOD_DIR/logs"
    say "capture logs deleted (--purge)"
else
    say "capture logs kept in $MOD_DIR/logs"
fi
[ -f "$MOD_DIR/backup/sm.conf.orig" ] || [ -f "$MOD_DIR/backup/sm_WCP.conf.orig" ] &&
    say "original config backups kept in $MOD_DIR/backup"

sync
say "removed $removed preload line(s)"
say "reboot to unload the shim"
