#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Called by build.sh after the G5 HUD objects are built.
set -eu
hc=$product/au/hicar
mb=$hc/mbedtls
aac=$hc/aacenc
z=$G5ROOT/lib/libz.so.1
test -f "$z" || { echo "Need G5ROOT with libz.so.1" >&2; exit 1; }
compile_hc() {
    "$ZIG" cc $TARGET $CFLAGS -std=gnu99 -fwrapv -DHICAR_CMU \
        -I"$mb/include" -I"$mb" '-DMBEDTLS_CONFIG_FILE=<hc_config.h>' \
        -I"$aac/include" -I"$aac/inc" -I"$aac/basic_op" "$@" \
        "$out/obj/g5_hud.o" "$out/obj/hud_out_g5.o" "$z" -lm -lpthread -ldl -lrt
}
set -- "$hc/nav517.c" "$hc/petal.c" "$hc/hc_json.c" "$hc/hc_crypto.c" "$mb"/library/*.c
compile_hc '-D__unused=__attribute__((unused))' -o "$out/hicar-probe" "$@" "$hc/probe.c" "$hc/nearby.c" "$hc/sha256.c" \
    "$hc/mic.c" "$hc/hc_auth.c" "$hc/hichain.c" "$hc/dmsdp.c" "$hc/hisight.c" \
    "$aac"/src/*.c "$aac"/basic_op/*.c
check_glibc "$out/hicar-probe"
if [ "${hc_test:-0}" = 1 ]; then
    compile_hc -UNDEBUG -o "$out/test_nav517" "$@" "$hc/test_nav517.c"
    : > "$out/qemu/hicar.frames"
    qemu-arm -L "$G5ROOT" "$out/hicar-probe" --version
    python3 "$hc/test_petal.py" qemu-arm -L "$G5ROOT" -E LD_LIBRARY_PATH=/svp/lib:/lib:/usr/lib \
        -E LD_PRELOAD="$out/qemu/libfake_remote.so" -E G5_FAKE_LOG="$out/qemu/hicar.frames" "$out/test_nav517"
    awk '/^frame 02 72 5c/ { print $7 }' "$out/qemu/hicar.frames" | paste -sd ' ' - |
        grep -qx '01 00 07 00 03 00 08 00 02 00 04 00 05 00 06 00 05 00 03 00 03 00'
    test "$(grep -c '^frame 02 72 5e 03 00 3c 00$' "$out/qemu/hicar.frames")" = 11
    echo "HiCar G5 arrows and distances passed"
    G5_FAKE_REMOTE="$out/qemu/libfake_remote.so" AASIM_ROOT="$G5ROOT" \
        sh "$hc/test_nav_projection.sh" --private "$out/hicar-probe"
fi
