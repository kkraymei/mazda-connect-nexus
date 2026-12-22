#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Sourced by the stick's scripts: the gauge's look for their jci-dialog notes (libdlgfont.so next to
# this file, source in au/hicar/dlgfont.c and dlgskin.c). Nothing is installed on the unit; its own
# dialogs keep their look.
#   dlg_setup <folder>   RAM copy + self-test; if anything is wrong the stock dialog is used
#   dlg_run <arguments>  jci-dialog in the foreground, returning its button number
# cphud-au/dialog_skin holds the style: fc (dark red, default), fd (white and blue) or off.
DLG=${DLG:-/jci/tools/jci-dialog}
DLG_LIB=
DLG_SKIN=

dlg_setup() {
    [ -f "$1/libdlgfont.so" ] || return 0
    DLG_SKIN=$(tr -cd 'a-z' 2>/dev/null < "$1/dialog_skin") || DLG_SKIN=
    # From RAM, so pulling the stick cannot take the file from under an open dialog; swapped in
    # whole, because the HUD and the gauge scripts may both do this.
    _dl=${R:-}/tmp/cphud-dlgfont.so
    { cp "$1/libdlgfont.so" "$_dl.$$" && mv -f "$_dl.$$" "$_dl"; } 2>/dev/null || { rm -f "$_dl.$$"; return 0; }
    # The library answers and exits before main; a loader that ignores it runs true, which says nothing.
    _dt=$(CPHUD_DLGFONT_SELFTEST=1 LD_PRELOAD=$_dl /bin/true 2>/dev/null) || _dt=
    [ "$_dt" != "dlgfont ok" ] || DLG_LIB=$_dl
    return 0
}

dlg_run() {
    _dr=0
    CPHUD_DLG_SKIN=$DLG_SKIN LD_PRELOAD=$DLG_LIB "$DLG" "$@" || _dr=$?
    case "$_dr" in
        132|134|135|136|139)       # crashed (not closed by killall): the plain dialog instead
            if [ -n "$DLG_LIB" ]; then DLG_LIB=; _dr=0; "$DLG" "$@" || _dr=$?; fi ;;
    esac
    return "$_dr"
}
