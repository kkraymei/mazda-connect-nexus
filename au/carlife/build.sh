#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$here/out
triplet=arm-cortexa9_neon-linux-gnueabi
tc=${M3TOOLCHAIN:-$HOME/m3-toolchain}
sysroot=$tc/$triplet/sysroot
simroot=${AASIM_ROOT:-$HOME/aa-sim/root}
viewer=${CARLIFE_VIEWER:-$root/au/hicar/out/hicar-view}
mkdir -p "$out"

case "${1:-test}" in
arm|test|package)
    # 0.8: the HUD output shared with HiCar (au/common/hud_out.cpp: the Android Auto shim's
    # GuidanceChangedForHUD, glyph table, street label and distance rounding from mazda/patches/common)
    "$tc/bin/$triplet-g++" --sysroot="$sysroot" -march=armv7-a -mtune=cortex-a9 -mfpu=neon \
        -std=c++11 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
        -I"$root/mazda/patches" -I"$sysroot/usr/include/dbus-1.0" -I"$sysroot/usr/lib/dbus-1.0/include" \
        -c -o "$out/hud_out.o" "$root/au/common/hud_out.cpp"
    "$tc/bin/$triplet-gcc" --sysroot="$sysroot" -march=armv7-a -mtune=cortex-a9 -mfpu=neon \
        -std=gnu99 -O2 -Wall -Wextra -Werror -I"$sysroot/usr/include/libusb-1.0" \
        -o "$out/carlife-probe" "$here/probe.c" "$here/usb.c" "$here/music.c" "$out/hud_out.o" \
        -lusb-1.0 -l:libdbus-1.so.3 -lrt
    "$tc/bin/$triplet-strip" "$out/carlife-probe"
    ;;
*) echo "usage: $0 arm|test|package" >&2; exit 2 ;;
esac

case "${1:-test}" in
test|package)
    if [ -z "${CARLIFE_VIEWER:-}" ]; then
        sh "$root/au/hicar/build.sh" viewer
    fi
    test -x "$viewer"
    ;;
esac

case "${1:-test}" in
test)
    "$tc/bin/$triplet-gcc" --sysroot="$sysroot" -march=armv7-a -mtune=cortex-a9 -mfpu=neon \
        -std=gnu99 -O2 -Wall -Wextra -Werror -I"$sysroot/usr/include/libusb-1.0" \
        -fPIC -shared -Wl,--no-undefined -o "$out/test_usb_device.so" "$here/test_usb_device.c" -ldl
    python3 "$here/test_probe.py" "$root" "$viewer" "$simroot" "$out/carlife-probe" "$out/test_usb_device.so"
    ;;
package)
    target=$root/dist/cphud-carlife-probe-0.8
    mkdir "$target"
    cp "$out/carlife-probe" "$target/"
    cp "$viewer" "$target/hicar-view"
    cp "$here/README.md" "$here/run-parked.sh" "$target/"
    (cd "$target" && sha256sum carlife-probe hicar-view run-parked.sh README.md > SHA256SUMS)
    printf '%s\n' "$target"
    ;;
esac
