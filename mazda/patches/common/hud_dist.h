// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Mazda HUD distance helpers shared by every HUD source: the Android Auto shim
// (blmjciaapa/hud/hud.cpp) and the HiCar / CarLife HUD output (au/common/hud_out.cpp).
// One rounding rule, so a maneuver distance looks the same on the HUD whichever
// phone protocol it came from.
//
// The HUD frame carries the distance as display value * 10 (one decimal) plus a
// Mazda unit: 1=m, 2=mi, 3=km, 4=yd, 5=ft (0 = none).

#ifndef LIBPATCH_COMMON_HUD_DIST_H
#define LIBPATCH_COMMON_HUD_DIST_H

#include <stdint.h>

// Quantize the display distance (value*10) to its natural on-HUD granularity, so
// a frame is only re-sent when the SHOWN figure would change — not on every
// position tick. mi/km are already 0.1-granular; m/yd/ft step by magnitude.
inline int32_t quantize_dist_x10(int32_t v, uint8_t mazda_unit)
{
    if (v < 0) return 0;
    if (mazda_unit == 2 || mazda_unit == 3) return v;        // mi/km: 0.1 already
    if (v >= 5000) return (v + 250) / 500 * 500;             // far  -> 50-unit steps
    if (v >= 1000) return (v +  50) / 100 * 100;             // mid  -> 10-unit steps
    if (v >=  200) return (v +  25) /  50 *  50;             // near ->  5-unit steps
    return v;                                                // final approach -> as-is
}

// Metres (a phone that only gives the raw distance, such as CarLife) to the HUD
// form, metric as Google Maps shows it in Australia: under 1 km in metres
// (quantized as above), from 1 km in km with one decimal.
inline void meters_to_hud(int32_t meters, int32_t *dist_x10, uint8_t *mazda_unit)
{
    if (meters < 0) meters = 0;
    if (meters > 10000000) meters = 10000000;                // 10,000 km: no overflow below
    const int32_t near = meters < 1000 ? quantize_dist_x10(meters * 10, 1) : 10000;
    if (near < 10000) {                                      // 975 m and up round to 1.0 km
        *mazda_unit = 1;
        *dist_x10 = near;
    } else {
        *mazda_unit = 3;
        *dist_x10 = (meters + 50) / 100;                     // km * 10, rounded
    }
}

#endif  // LIBPATCH_COMMON_HUD_DIST_H
