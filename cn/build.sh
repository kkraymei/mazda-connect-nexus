#!/bin/sh
# Build and test the CN (Desay SV G5, KD5J/KD5T-31-042.1) components.
#
#   sh product/cn/build.sh arm     -> product/cn/out/{g5hud,libcphud-cn-carlife.so}
#   sh product/cn/build.sh test    host unit tests, then the ARM builds under
#                                  qemu-arm on the G5 root (needs G5ROOT)
#   sh product/cn/build.sh clean
#
# Toolchain: Zig (ZIG, default ~/zig/zig) targeting arm-linux-gnueabihf with
# glibc 2.15, the head unit's own (eglibc 2.15, /lib/ld-linux-armhf.so.3); the
# AU m3-toolchain is soft-float and cannot build for the G5. Nothing links the
# G5's libraries at build time: libremote is opened at run time, the CarLife
# entries are interposed by name. G5ROOT (default ~/g5-root, made by
# devkit/cn/mkroot.sh from a firmware sample) supplies HiCar's libz and the qemu libraries.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
product=$(cd "$here/.." && pwd)
out=$here/out
ZIG=${ZIG:-$HOME/zig/zig}
G5ROOT=${G5ROOT:-$HOME/g5-root}
TARGET="-target arm-linux-gnueabihf.2.15 -mcpu=cortex_a15"
CFLAGS="-O2 -Wall -Wextra -g0 -fno-strict-aliasing -D_FILE_OFFSET_BITS=64 -DCPHUD_LEFT_HAND_TRAFFIC=0"
# Hidden by default: inside carlifeservice the hook exports only the two CarLife entries it interposes.
CXXFLAGS="$CFLAGS -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fvisibility=hidden -I$product/mazda/patches"

need_zig() {
    [ -x "$ZIG" ] || { echo "build: no Zig at $ZIG (see product/cn/README.md)" >&2; exit 1; }
}

# Symbol versions the head unit cannot provide (anything newer than GLIBC_2.15).
check_glibc() {
    bad=$(readelf -W -V "$1" | grep -o 'GLIBC_[0-9.]*' | sort -u |
          awk -F_ '{split($2,v,"."); if (v[1] > 2 || (v[1] == 2 && v[2] > 15)) print}')
    [ -z "$bad" ] || { echo "build: $1 needs $bad (head unit has 2.15)" >&2; exit 1; }
}

arm() {
    need_zig
    mkdir -p "$out/obj"
    for s in hud/g5_hud hud/hud_out_g5 carlife/hook; do
        o=$out/obj/$(basename "$s").o
        # shellcheck disable=SC2086
        "$ZIG" c++ $TARGET $CXXFLAGS -fPIC -c "$here/$s.cpp" -o "$o"
    done
    # shellcheck disable=SC2086
    "$ZIG" cc $TARGET $CFLAGS -c "$here/tools/g5hud.c" -o "$out/obj/g5hud.o"
    # shellcheck disable=SC2086
    "$ZIG" cc $TARGET -s -o "$out/g5hud" "$out/obj/g5hud.o" "$out/obj/g5_hud.o" "$out/obj/hud_out_g5.o" -ldl -lpthread
    # shellcheck disable=SC2086
    "$ZIG" cc $TARGET -s -shared -Wl,-soname,libcphud-cn-carlife.so -o "$out/libcphud-cn-carlife.so" \
        "$out/obj/hook.o" "$out/obj/g5_hud.o" "$out/obj/hud_out_g5.o" -ldl -lpthread
    "$ZIG" c++ $TARGET $CXXFLAGS -c "$here/carplay/bridge.cpp" -o "$out/obj/bridge.o"
    "$ZIG" c++ $TARGET $CXXFLAGS -c "$product/mazda/patches/ipoddev_full_auth/iap2_parser.cpp" -o "$out/obj/iap2_parser.o"
    "$ZIG" cc $TARGET -s -o "$out/g5carplay" "$out/obj/bridge.o" "$out/obj/iap2_parser.o" "$out/obj/g5_hud.o" "$out/obj/hud_out_g5.o" -ldl -lpthread
    for f in "$out/g5hud" "$out/libcphud-cn-carlife.so" "$out/g5carplay"; do
        check_glibc "$f"
        # No C++ runtime: the hook lives inside carlifeservice's own libstdc++.
        if readelf -W -d "$f" | grep -q -E 'libc\+\+|libstdc\+\+'; then echo "build: $f links a C++ runtime" >&2; exit 1; fi
    done
    echo "built: $out/g5hud $out/g5carplay $out/libcphud-cn-carlife.so"
}

host_test() {
    mkdir -p "$out/host"
    g++ -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -DCPHUD_LEFT_HAND_TRAFFIC=0 \
        -I"$product/mazda/patches" -o "$out/host/host_test" \
        "$here/test/host_test.cpp" "$here/hud/g5_hud.cpp" "$here/hud/hud_out_g5.cpp" -ldl -lpthread
    (cd "$out/host" && ./host_test)
}

qemu_test() {
    [ -e "$G5ROOT/lib/ld-linux-armhf.so.3" ] || { echo "build: no G5 root at $G5ROOT (sh devkit/cn/mkroot.sh)" >&2; exit 1; }
    t=$out/qemu
    mkdir -p "$t"
    # shellcheck disable=SC2086
    "$ZIG" cc $TARGET -O2 -shared -o "$t/libfake_remote.so" "$here/test/fake_remote.c"
    # shellcheck disable=SC2086
    "$ZIG" cc $TARGET -O2 -shared -DVEHICLE_LIB -Wl,-soname,libfakevehicle.so -o "$t/libfakevehicle.so" "$here/test/carlife_harness.c"
    # shellcheck disable=SC2086
    "$ZIG" cc $TARGET -O2 -o "$t/carlife_harness" "$here/test/carlife_harness.c" -L"$t" -lfakevehicle
    sh "$here/test/qemu.sh" "$G5ROOT" "$out" "$here/test"
}

case "${1:-arm}" in
    arm) arm ;;
    hicar) arm; . "$here/hicar.sh" ;;
    test-hicar) arm; mkdir -p "$out/qemu"
        "$ZIG" cc $TARGET -O2 -shared -o "$out/qemu/libfake_remote.so" "$here/test/fake_remote.c"
        hc_test=1; . "$here/hicar.sh" ;;
    test) host_test; arm; qemu_test; hc_test=1; . "$here/hicar.sh" ;;
    clean) rm -rf "$out" ;;
    *) echo "usage: build.sh arm|hicar|test|test-hicar|clean" >&2; exit 2 ;;
esac
