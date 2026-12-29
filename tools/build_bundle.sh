#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build every part from source and lay it out as a bundle for the stick maker:
#   product/out/bundle-<version>/   every feature, in stick layout, plus bundle.json
# The stick maker (product/stickmaker) then copies only the features you tick.
#
# WSL / Linux, from anywhere:
#   M3TOOLCHAIN=$HOME/m3-toolchain sh product/tools/build_bundle.sh [output dir]
# Needs: the m3-toolchain (git clone https://github.com/lmagder/m3-toolchain ~/m3-toolchain), node
# (the gauge page), python3. Optional: AASIM_ROOT (the unit's libraries, for the HiCar viewer; without
# it au/hicar/pinned/hicar-view is used).
#   TESTS=0          skip the devkit test suites (they run when devkit/ is next to product/)
#   WITH_DIAG=0|1    leave out / insist on the diagnostics (default: included when devkit/ has them)
#   FORCE=1          replace an existing bundle; it stays as it is until the new one is complete
#   COVERS=1         put the local cover pictures in the gauge page: for your own car only, never for a
#                    published bundle (left out by default)
#   CN=auto|0|1      the CN (Desay SV G5) parts in cn/: built when Zig is there (ZIG, default ~/zig/zig);
#                    their qemu tests run when the G5 root is there too (G5ROOT, devkit/cn/mkroot.sh)
set -eu
P=$(cd "$(dirname "$0")/.." && pwd)            # product/
DEV=$(cd "$P/.." && pwd)/devkit                 # devkit/, only in the full (private) checkout
VER=$(tr -d '[:space:]' < "$P/au/VERSION")
TC=${M3TOOLCHAIN:-$HOME/m3-toolchain}
OUT=${1:-$P/out/bundle-$VER}
TESTS=${TESTS:-1}
WITH_DIAG=${WITH_DIAG:-auto}
CN=${CN:-auto}
ZIG=${ZIG:-$HOME/zig/zig}
G5ROOT=${G5ROOT:-$HOME/g5-root}
die() { echo "build_bundle: $*" >&2; exit 1; }

[ -x "$TC/bin/arm-cortexa9_neon-linux-gnueabi-gcc" ] || die "no m3-toolchain at $TC (set M3TOOLCHAIN)"
command -v node > /dev/null || die "node is needed for the gauge page"
if [ -e "$OUT" ]; then
    [ "${FORCE:-0}" = 1 ] || die "$OUT exists (FORCE=1 replaces it)"
    [ -f "$OUT/bundle.json" ] || die "$OUT is not a bundle (no bundle.json): not replaced"
fi
DEST=$OUT                                       # laid out in OUT, next to it, and renamed when complete
OUT=
LOGS=$(mktemp -d)
trap 'rm -rf "$LOGS" ${OUT:+"$OUT"}' EXIT
trap 'exit 1' HUP INT TERM

# --- tests (full checkout only) ------------------------------------------------------------
if [ "$TESTS" = 1 ] && [ -d "$DEV/au/test" ]; then
    echo "== tests"
    make -s -C "$DEV/test" host-test > "$LOGS/host.log" 2>&1 || { tail -30 "$LOGS/host.log"; die "HUD unit tests failed"; }
    bash "$DEV/au/tools/testpar.sh" "$DEV/au/test/run.sh" > "$LOGS/au.log" 2>&1 || { grep -E "FAIL" "$LOGS/au.log"; die "installer tests failed"; }
    tail -1 "$LOGS/au.log"
    sh "$DEV/au/usb/cphud-hicar/hicard.test.sh" > "$LOGS/hicard.log" 2>&1 || { tail -20 "$LOGS/hicard.log"; die "HiCar daemon tests failed"; }
    tail -1 "$LOGS/hicard.log"
    sh "$DEV/au/usb/combo/combo.test.sh" > "$LOGS/combo.log" 2>&1 || { tail -20 "$LOGS/combo.log"; die "combo stick tests failed"; }
    tail -1 "$LOGS/combo.log"
    sh "$DEV/test/usbmgr_hook/run.sh" > "$LOGS/um.log" 2>&1 || { tail -20 "$LOGS/um.log"; die "usbmgr shim tests failed"; }
    sh "$DEV/test/ipoddev_hook/run.sh" > "$LOGS/iap2.log" 2>&1 || { tail -20 "$LOGS/iap2.log"; die "iAP2 hook tests failed"; }
else
    echo "== tests skipped (no devkit/ or TESTS=0)"
fi

# --- cross-compile -------------------------------------------------------------------------
echo "== shims ($VER)"
make -s -C "$P/mazda" M3TOOLCHAIN="$TC" BUILD_DIR=build-bundle \
    blmjcicarplay svcjcinavi blmjciaapa aap_service svcjciusbmgr ipoddev_full_auth > "$LOGS/make.log" 2>&1 ||
    { tail -30 "$LOGS/make.log"; die "shim build failed"; }
REL=$P/mazda/build-bundle/release
for s in blmjcicarplay svcjcinavi blmjciaapa aap_service svcjciusbmgr ipoddev_full_auth; do
    f=$REL/libpatch-$s.so
    file "$f" | grep -q 'ELF 32-bit LSB shared object, ARM' || die "$f is not an ARM .so"
    # The unit's libstdc++ is 6.0.14: nothing newer than GLIBCXX_3.4.14 may be needed.
    bad=$(readelf -V "$f" | grep -oE 'GLIBCXX_3\.4\.[0-9]+' | sort -u | awk -F. '$3 > 14')
    [ -z "$bad" ] || die "$f needs $bad (the unit has GLIBCXX_3.4.14)"
done
echo "== HiCar + CarLife"
M3TOOLCHAIN=$TC sh "$P/au/hicar/build.sh" arm > "$LOGS/hicar.log" 2>&1 || { tail -30 "$LOGS/hicar.log"; die "HiCar build failed"; }
VIEW=$P/au/hicar/out/hicar-view
if [ ! -f "$VIEW" ]; then
    VIEW=$P/au/hicar/pinned/hicar-view
    echo "   hicar-view: using the pinned build (no AASIM_ROOT)"
fi
CARLIFE_VIEWER=$VIEW M3TOOLCHAIN=$TC sh "$P/au/carlife/build.sh" arm > "$LOGS/carlife.log" 2>&1 || { tail -30 "$LOGS/carlife.log"; die "CarLife build failed"; }
if [ "$CN" = 1 ] || { [ "$CN" = auto ] && [ -x "$ZIG" ]; }; then
    echo "== CN (G5)"
    if [ "$TESTS" = 1 ] && [ -e "$G5ROOT/lib/ld-linux-armhf.so.3" ]; then
        ZIG=$ZIG G5ROOT=$G5ROOT sh "$P/cn/build.sh" test > "$LOGS/cn.log" 2>&1 || { tail -30 "$LOGS/cn.log"; die "CN build or tests failed"; }
        tail -1 "$LOGS/cn.log"
    else
        cn_target=arm
        if [ -f "$G5ROOT/lib/libz.so.1" ]; then cn_target=hicar; fi
        ZIG=$ZIG G5ROOT=$G5ROOT sh "$P/cn/build.sh" "$cn_target" > "$LOGS/cn.log" 2>&1 || { tail -30 "$LOGS/cn.log"; die "CN build failed"; }
        echo "   CN qemu tests skipped (no G5 root or TESTS=0)"
    fi
    CN_BUILT=1
else
    echo "== CN skipped (no Zig at $ZIG)"
    CN_BUILT=0
fi
echo "== gauge page"
node "$P/au/ui/trial/package.js" "$LOGS/gauge" > "$LOGS/gauge.log" 2>&1 || { cat "$LOGS/gauge.log"; die "gauge package failed"; }
grep '^with ' "$LOGS/gauge.log" | sed 's/^/   /' || :

# --- lay out -------------------------------------------------------------------------------
echo "== bundle $DEST"
mkdir -p "$(dirname "$DEST")"
OUT=$(mktemp -d "$(dirname "$DEST")/.building-XXXXXX")
chmod 755 "$OUT"
A=$OUT/cphud-au
mkdir -p "$A/hicar" "$A/iap2" "$OUT/cphud-gauge-trial"
U=$P/au/usb
cp "$U/combo/t" "$OUT/t"                         # starts the gauge too when the stick has it
cp "$U/tweaks.sh" "$U/combo/gauge-after-hud.sh" "$OUT/"
for f in run.sh install.sh uninstall.sh common.sh dlg.sh dialog_skin probe.sh start_delay libpatch.conf; do cp "$U/cphud-au/$f" "$A/"; done
echo "$VER" > "$A/VERSION"
for s in blmjcicarplay svcjcinavi blmjciaapa aap_service svcjciusbmgr; do cp "$REL/libpatch-$s.so" "$A/"; done
cp "$P/install/ipoddev-hook-install.sh" "$A/iap2/install.sh"
cp "$P/install/ipoddev-hook-uninstall.sh" "$A/iap2/uninstall.sh"
cp "$REL/libpatch-ipoddev_full_auth.so" "$A/iap2/"
H=$P/au/hicar/out
cp "$H/hicar-probe" "$H/libdlgfont.so" "$P/au/carlife/out/carlife-probe" "$A/hicar/"
cp "$H/libdlgfont.so" "$A/"                     # the look of the stick's own notes (dlg.sh)
cp "$VIEW" "$A/hicar/hicar-view"
for f in hicard.sh say.sh guimount.sh hicar-button.js carlife.conf; do cp "$U/cphud-hicar/$f" "$A/hicar/"; done
cat "$U/cphud-hicar/hicar-base.conf" "$U/cphud-hicar/resident.conf" "$P/au/hicar/nav-hud.conf" > "$A/hicar/hicar.conf"
cp "$LOGS/gauge/cphud-gauge-trial/"* "$OUT/cphud-gauge-trial/"
cp "$LOGS/gauge/tweaks.sh" "$OUT/gauge.sh"
if [ "$CN_BUILT" = 1 ]; then
    mkdir -p "$OUT/cn"
    cp "$P/cn/out/libcphud-cn-carlife.so" "$P/cn/out/g5hud" "$P/cn/arrows.conf" "$OUT/cn/"
    mkdir -p "$OUT/cn/experimental"
    cp "$P/cn/out/g5carplay" "$OUT/cn/experimental/"
    if [ -f "$G5ROOT/lib/libz.so.1" ]; then
        cp "$P/cn/out/hicar-probe" "$P/au/hicar/nav-hud.conf" "$OUT/cn/experimental/"
    fi
    tr -d '[:space:]' < "$P/cn/VERSION" > "$OUT/cn/VERSION"
    echo >> "$OUT/cn/VERSION"
fi
D=$DEV/au/usb/cphud-au-diag
if [ "$WITH_DIAG" = 1 ] || { [ "$WITH_DIAG" = auto ] && [ -d "$D" ]; }; then
    [ -d "$D" ] || die "WITH_DIAG=1 but there is no $D"
    for f in signals.sh diag.sh uiprobe.sh bootwatch.sh gpsread capture_seconds touch_seconds; do cp "$D/$f" "$A/"; done
    echo "   diagnostics included (devkit)"
fi

# Scripts run under busybox sh on the unit: no CR may slip in from a Windows checkout.
if grep -rlI "$(printf '\r')" "$OUT" > "$LOGS/cr" 2>/dev/null; then cat "$LOGS/cr"; die "CR line endings in the files above"; fi
GIT=$(git -C "$P" describe --always --dirty 2>/dev/null || echo unknown)
COVERS_IN=0
if grep -q '^with the local cover pictures' "$LOGS/gauge.log"; then COVERS_IN=1; fi
python3 - "$OUT" "$VER" "$GIT" "$COVERS_IN" <<'PYEOF'
import hashlib, json, os, sys, time
root, ver, git, covers = sys.argv[1:5]
files = {}
for d, _, names in os.walk(root):
    for n in sorted(names):
        p = os.path.join(d, n)
        files[os.path.relpath(p, root).replace(os.sep, "/")] = hashlib.sha256(open(p, "rb").read()).hexdigest()
json.dump({"version": ver, "git": git, "built": time.strftime("%Y-%m-%d %H:%M:%S"),
           "covers": covers == "1", "files": files},
          open(os.path.join(root, "bundle.json"), "w"), indent=1, sort_keys=True)
print("   %d files" % len(files))
PYEOF
# --- take the place of the old one, which comes back if that fails ---------------------------
trap '' HUP INT TERM
OLD=
if [ -e "$DEST" ]; then
    OLD=$OUT.old
    mv "$DEST" "$OLD" || die "cannot move $DEST (is it open somewhere?): it stays as it was"
fi
if ! mv "$OUT" "$DEST"; then
    if [ -n "$OLD" ]; then mv "$OLD" "$DEST" || die "the old bundle is in $OLD"; fi
    die "cannot put the new bundle at $DEST"
fi
OUT=
if [ -n "$OLD" ]; then rm -rf "$OLD"; fi
echo "== done: $DEST"
if [ "$COVERS_IN" = 1 ]; then echo "   with the local cover pictures: do not publish this bundle"; fi
echo "   open the stick maker (product/stickmaker/StickMaker.cmd) and pick this folder as the source"
