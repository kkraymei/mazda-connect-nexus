#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build and test hicar-probe. Run from anywhere in WSL/Linux.
#   sh au/hicar/build.sh test    host unit tests + end-to-end tests (fake phone, fake sysfs)
#   sh au/hicar/build.sh arm     cross-compile au/hicar/out/hicar-probe for the CMU
#                                (M3TOOLCHAIN, default ~/m3-toolchain)
#   sh au/hicar/build.sh viewer  cross-compile only the shared CMU player
#   sh au/hicar/build.sh qemu    run the ARM build under qemu-arm against the fake phone
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=$HERE/out
MBED=$HERE/mbedtls
# HiChain pairing (probe 8): our C plus the mbedtls subset (warnings are ours only)
AUTH_SRC="$HERE/hc_auth.c $HERE/hichain.c $HERE/hc_json.c $HERE/hc_crypto.c $HERE/dmsdp.c $HERE/hisight.c"
MBED_SRC=$(ls "$MBED"/library/*.c)
MBED_INC="-I$MBED/include -I$MBED -DMBEDTLS_CONFIG_FILE=<hc_config.h>"
# 13: the microphone's AAC encoder, VisualOn's vo-aacenc (Apache-2.0, aacenc/NOTICE), C only.
# -fwrapv: its fixed-point saturation (basic_op.h L_add and others) relies on wrapping signed overflow.
AAC_SRC=$(ls "$HERE"/aacenc/src/*.c "$HERE"/aacenc/basic_op/*.c)
AAC_INC="-I$HERE/aacenc/include -I$HERE/aacenc/inc -I$HERE/aacenc/basic_op"
SRC="$HERE/probe.c $HERE/nearby.c $HERE/sha256.c $HERE/mic.c $HERE/nav517.c $HERE/petal.c $AUTH_SRC"
NAV_TEST="$HERE/test_nav517.c $HERE/nav517.c $HERE/petal.c $HERE/hc_json.c $HERE/hc_crypto.c"
CFLAGS="-std=gnu99 -O2 -Wall -Wextra -Werror"
mkdir -p "$OUT"
# The parallel test runner is a devkit tool; without it (public product checkout) suites run serially.
TESTPAR=$ROOT/../devkit/au/tools/testpar.sh
suite() { if [ -f "$TESTPAR" ]; then bash "$TESTPAR" "$@"; else sh "$@"; fi; }

# Truncating snprintf into fixed buffers is deliberate (paths, interface names); newer host gcc
# warns about it, the toolchain's gcc does not know the option.
HOSTFLAGS="$CFLAGS -Wno-format-truncation"
# mbedtls compiled once per target into a static archive (no -Werror: not our code).
# -fno-strict-aliasing: the toolchain gcc 4.9 at -O2 otherwise miscompiles GHASH in gcm.c
# (wrong GCM tags on the ARM build only; test_crypto-arm catches it).
# The static libraries are rebuilt only when their key changes: the compiler (--version), the
# command and flags, and every source and header they are made of (sha256). The key is kept next
# to the archive (<lib>.a.key); a missing or different key rebuilds it, objects compiled in
# parallel (HICAR_JOBS, default nproc). HICAR_REBUILD=1 rebuilds anyway.
JOBS=${HICAR_JOBS:-$(nproc 2>/dev/null || echo 4)}
libkey() {  # libkey <cc> <flags> <files...>: the key of one library build
    cc=$1; fl=$2; shift 2
    { echo "$cc $fl"; $cc --version 2>&1 | head -1; cat "$@"; } | sha256sum | cut -c1-64
}
cclib() {  # cclib <name> <cc> <out.a> <flags> <headers> <sources...>
    name=$1; cc=$2; a=$3; fl=$4; hdr=$5; shift 5
    key=$(libkey "$cc" "$fl" $hdr "$@")
    if [ -z "${HICAR_REBUILD:-}" ] && [ -s "$a" ] && [ "$(cat "$a.key" 2>/dev/null)" = "$key" ]; then
        echo "$name: $(basename "$a") up to date (cached)"; return 0
    fi
    d=$OUT/$name-$(basename "$a" .a); rm -rf "$d" "$a" "$a.key"; mkdir -p "$d"
    n=0
    for f in "$@"; do
        ( $cc $fl -c "$f" -o "$d/$(basename "$f" .c).o" || : > "$d/FAILED" ) &
        n=$((n + 1)); [ "$n" -ge "$JOBS" ] && { wait; n=0; }
    done
    wait
    [ ! -e "$d/FAILED" ] || { echo "$name: compile failed" >&2; return 1; }
    ${AR:-ar} rcs "$a" "$d"/*.o
    echo "$key" > "$a.key"
    echo "$name: $(basename "$a") built ($# objects)"
}
MBED_HDR=$(find "$MBED/include" "$MBED" -maxdepth 2 -name '*.h' | sort)
AAC_HDR=$(find "$HERE/aacenc" -name '*.h' | sort)
# mbedtls compiled once per target into a static archive (no -Werror: not our code).
# -fno-strict-aliasing: the toolchain gcc 4.9 at -O2 otherwise miscompiles GHASH in gcm.c
# (wrong GCM tags on the ARM build only; test_crypto-arm catches it).
mbed() {  # mbed <cc> <out.a> [flags...]
    cc=$1; a=$2; shift 2
    cclib mbed "$cc" "$a" "-std=gnu99 -O2 -fno-strict-aliasing $* $MBED_INC" "$MBED_HDR" $MBED_SRC
}
aacenc() {  # aacenc <cc> <out.a> [flags...]
    cc=$1; a=$2; shift 2
    cclib aac "$cc" "$a" "-std=gnu99 -O2 -fwrapv -D__unused= -w $* $AAC_INC" "$AAC_HDR" $AAC_SRC
}
host() {
    mbed gcc "$OUT/libmbed-host.a" -fsanitize=address,undefined
    aacenc gcc "$OUT/libaacenc-host.a" -fsanitize=address
    # the test programs and the probe link at the same time (each one ASan, a few seconds)
    rm -f "$OUT/.host-failed"
    hl() { "$@" || : > "$OUT/.host-failed"; }
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC $AAC_INC -o "$OUT/test_mic" "$HERE/test_mic.c" "$HERE/mic.c" "$HERE/hc_crypto.c" "$OUT/libaacenc-host.a" "$OUT/libmbed-host.a" -lm &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined -o "$OUT/test_nearby" "$HERE/test_nearby.c" "$HERE/nearby.c" "$HERE/sha256.c" &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC -o "$OUT/test_crypto" "$HERE/test_crypto.c" "$HERE/hc_crypto.c" "$OUT/libmbed-host.a" &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC -o "$OUT/test_hichain" "$HERE/test_hichain.c" $AUTH_SRC "$HERE/nearby.c" "$HERE/sha256.c" "$OUT/libmbed-host.a" &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC -o "$OUT/test_dmsdp" "$HERE/test_dmsdp.c" $AUTH_SRC "$HERE/nearby.c" "$HERE/sha256.c" "$OUT/libmbed-host.a" &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC -o "$OUT/test_hisight" "$HERE/test_hisight.c" $AUTH_SRC "$HERE/nearby.c" "$HERE/sha256.c" "$OUT/libmbed-host.a" &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC $AAC_INC -o "$OUT/hicar-probe-host" $SRC "$OUT/libaacenc-host.a" "$OUT/libmbed-host.a" -l:libz.so.1 -lm &
    hl gcc $HOSTFLAGS -fsanitize=address,undefined $MBED_INC -o "$OUT/test_nav517" $NAV_TEST "$OUT/libmbed-host.a" -l:libz.so.1 -lm &
    wait
    [ ! -e "$OUT/.host-failed" ] || { rm -f "$OUT/.host-failed"; echo "host build failed" >&2; return 1; }
}

build_viewer() {
    # Use the unit's GStreamer 0.10 libraries so newer symbols fail to link.
    R=${AASIM_ROOT:-$HOME/aa-sim/root}
    GI="-I$S/usr/include/gstreamer-0.10 -I$S/usr/include/glib-2.0 -I$S/usr/lib/glib-2.0/include -I$S/usr/include/libxml2 -I$S/usr/include/dbus-1.0 -I$S/usr/lib/dbus-1.0/include"
    $ARM -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-parameter $GI -o "$OUT/hicar-view" "$HERE/hicar-view.c" \
        -L"$R/usr/lib" -L"$R/lib" -Wl,-rpath-link,"$R/usr/lib":"$R/lib" -Wl,--no-undefined \
        -l:libgstapp-0.10.so.0 -l:libgstbase-0.10.so.0 -l:libgstreamer-0.10.so.0 \
        -l:libgobject-2.0.so.0 -l:libglib-2.0.so.0 -l:libdbus-1.so.3 -lrt
    "$T-strip" "$OUT/hicar-view"
    echo "built $OUT/hicar-view ($(wc -c < "$OUT/hicar-view") bytes)"
}

case "${1:-test}" in
test)
    gcc $HOSTFLAGS -o "$OUT/test_phone_addr" "$HERE/test_phone_addr.c"
    "$OUT/test_phone_addr"
    host
    python3 "$HERE/test_petal.py" "$OUT/test_nav517"
    (cd "$ROOT" && "$OUT/test_nearby" && "$OUT/test_crypto" && "$OUT/test_hichain" && "$OUT/test_dmsdp" && "$OUT/test_hisight")
    "$OUT/test_mic" "$OUT/mic-test.aac" "$OUT/mic-test-in.raw"
    # an independent decoder for the encoder's output, when there is one (MIC_FFMPEG or ffmpeg on PATH)
    if command -v "${MIC_FFMPEG:-ffmpeg}" > /dev/null 2>&1; then python3 "$HERE/mic_check.py" "$OUT/mic-test.aac" "$OUT/mic-test-in.raw" "${MIC_FFMPEG:-ffmpeg}"
    else echo "mic_check: skipped (no ffmpeg; MIC_FFMPEG=path to run it)"; fi
    suite "$HERE/test_probe.sh" "$OUT/hicar-probe-host"
    sh "$HERE/stick.test.sh" "$OUT/hicar-probe-host"
    ;;
arm|viewer)
    TC=${M3TOOLCHAIN:-$HOME/m3-toolchain}
    T=$TC/bin/arm-cortexa9_neon-linux-gnueabi
    S=$TC/arm-cortexa9_neon-linux-gnueabi/sysroot
    ARM="$T-gcc --sysroot=$S -march=armv7-a -mtune=cortex-a9 -mfpu=neon"
    if [ "$1" = viewer ]; then
        build_viewer
        exit
    fi
    AR=$T-ar mbed "$ARM" "$OUT/libmbed-arm.a"
    AR=$T-ar aacenc "$ARM" "$OUT/libaacenc-arm.a"
    "$T-g++" --sysroot="$S" -march=armv7-a -mtune=cortex-a9 -mfpu=neon \
        -std=c++11 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
        -I"$ROOT/mazda/patches" -I"$S/usr/include/dbus-1.0" -I"$S/usr/lib/dbus-1.0/include" \
        -c -o "$OUT/hicar-hud.o" "$HERE/../common/hud_out.cpp"
    $ARM $CFLAGS $MBED_INC $AAC_INC -DHICAR_CMU -o "$OUT/hicar-probe" $SRC "$OUT/hicar-hud.o" "$OUT/libaacenc-arm.a" "$OUT/libmbed-arm.a" -l:libdbus-1.so.3 -lz -lrt -lm
    $ARM $CFLAGS $MBED_INC -DHICAR_CMU -o "$OUT/test_nav517-arm" $NAV_TEST "$OUT/hicar-hud.o" "$OUT/libmbed-arm.a" -l:libdbus-1.so.3 -lz -lm
    "$T-strip" "$OUT/hicar-probe"
    echo "built $OUT/hicar-probe ($(wc -c < "$OUT/hicar-probe") bytes)"
    # the crypto and HiChain unit tests as ARM programs too (32-bit limbs in mbedtls bignum), for qemu
    $ARM $CFLAGS $MBED_INC -o "$OUT/test_crypto-arm" "$HERE/test_crypto.c" "$HERE/hc_crypto.c" "$OUT/libmbed-arm.a"
    $ARM $CFLAGS $MBED_INC $AAC_INC -o "$OUT/test_mic-arm" "$HERE/test_mic.c" "$HERE/mic.c" "$HERE/hc_crypto.c" "$OUT/libaacenc-arm.a" "$OUT/libmbed-arm.a" -lm
    $ARM $CFLAGS $MBED_INC -o "$OUT/test_hichain-arm" "$HERE/test_hichain.c" $AUTH_SRC "$HERE/nearby.c" "$HERE/sha256.c" "$OUT/libmbed-arm.a"
    $ARM $CFLAGS $MBED_INC -o "$OUT/test_dmsdp-arm" "$HERE/test_dmsdp.c" $AUTH_SRC "$HERE/nearby.c" "$HERE/sha256.c" "$OUT/libmbed-arm.a"
    $ARM $CFLAGS $MBED_INC -o "$OUT/test_hisight-arm" "$HERE/test_hisight.c" $AUTH_SRC "$HERE/nearby.c" "$HERE/sha256.c" "$OUT/libmbed-arm.a"
    # Dialog fonts + look (only preloaded into the stick's own jci-dialog notes) + its render test.
    "$T-gcc" --sysroot="$S" -march=armv7-a -mtune=cortex-a9 -mfpu=neon $CFLAGS -fPIC -shared \
        -fvisibility=hidden -o "$OUT/libdlgfont.so" "$HERE/dlgfont.c" "$HERE/dlgskin.c" -ldl
    "$T-strip" "$OUT/libdlgfont.so"
    "$T-gcc" --sysroot="$S" -march=armv7-a -mtune=cortex-a9 -mfpu=neon $CFLAGS -o "$OUT/dlgfont_test" "$HERE/dlgfont_test.c" -ldl
    echo "built $OUT/libdlgfont.so ($(wc -c < "$OUT/libdlgfont.so") bytes)"
    # The viewer links against the unit's own GStreamer 0.10 libraries (AASIM_ROOT, taken from the
    # firmware): without them it is skipped and the stick uses pinned/hicar-view.
    if [ -d "${AASIM_ROOT:-$HOME/aa-sim/root}/usr/lib/gstreamer-0.10" ]; then build_viewer
    else echo "hicar-view: skipped (no AASIM_ROOT with the unit's libraries)"; rm -f "$OUT/hicar-view"; fi
    # [10.2] test only (view.test.sh): a stand-in /dev/fb0 that logs the viewer's GUI alpha ioctls
    "$T-gcc" --sysroot="$S" -march=armv7-a -mtune=cortex-a9 -mfpu=neon $CFLAGS -fPIC -shared \
        -o "$OUT/libfbspy.so" "$HERE/fbspy.c" -ldl
    ;;
font)
    # Draw Chinese + English with the unit's own cairo/FreeType, with and without the shim:
    # out/font-stock.png (built-in stroke font), out/font-dlgfont.png (unit CJK font, x1.3).
    SIMROOT=${AASIM_ROOT:-$HOME/aa-sim/root}
    for mode in stock dlgfont; do
        pre=""; [ "$mode" = dlgfont ] && pre="-E LD_PRELOAD=$OUT/libdlgfont.so"
        echo "== $mode"
        qemu-arm -L "$SIMROOT" $pre "$OUT/dlgfont_test" "$OUT/font-$mode.png" 22 \
            "HiCar 测试" "1. CarPlay 盒拨到有线" "2. 插入华为手机，手机上点「连接」" "Plug in the Huawei phone"
    done
    qemu-arm -L "$SIMROOT" -E CPHUD_DLGFONT_SELFTEST=1 -E LD_PRELOAD="$OUT/libdlgfont.so" "$OUT/hicar-probe" --version; echo "selftest exit $?"
    qemu-arm -L "$SIMROOT" -E CPHUD_DLGFONT_SELFTEST=1 -E CPHUD_DLG_FONT=/nonexistent -E LD_PRELOAD="$OUT/libdlgfont.so" "$OUT/hicar-probe" --version; echo "selftest with a missing font exit $? (the fallback regular font may still load)"
    ;;
qemu)
    SIMROOT=${AASIM_ROOT:-$HOME/aa-sim/root}
    JCI_SERVICE_BUS=unix:path=/nonexistent/test-hicar python3 "$HERE/test_petal.py" qemu-arm -L "$SIMROOT" "$OUT/test_nav517-arm"
    printf '#!/bin/sh\nexec qemu-arm -L %s %s "$@"\n' "$SIMROOT" "$OUT/hicar-probe" > "$OUT/hicar-probe-qemu"
    chmod +x "$OUT/hicar-probe-qemu"
    # 13: the encoder as built for the unit (fixed point, 32-bit), its output checked like the host one
    qemu-arm -L "$SIMROOT" "$OUT/test_mic-arm" "$OUT/mic-test-arm.aac" "$OUT/mic-test-arm-in.raw"
    if command -v "${MIC_FFMPEG:-ffmpeg}" > /dev/null 2>&1; then python3 "$HERE/mic_check.py" "$OUT/mic-test-arm.aac" "$OUT/mic-test-arm-in.raw" "${MIC_FFMPEG:-ffmpeg}"; fi
    (cd "$ROOT" && qemu-arm -L "$SIMROOT" "$OUT/test_crypto-arm" && qemu-arm -L "$SIMROOT" "$OUT/test_hichain-arm" && qemu-arm -L "$SIMROOT" "$OUT/test_dmsdp-arm" && qemu-arm -L "$SIMROOT" "$OUT/test_hisight-arm")
    suite "$HERE/test_probe.sh" "$OUT/hicar-probe-qemu" net-only
    sh "$HERE/view.test.sh"
    ;;
*) echo "usage: build.sh test|arm|viewer|qemu" >&2; exit 2 ;;
esac
