// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Adapted from headunit (https://github.com/Trevelopment/headunit),
// licensed under GNU AGPL v3.
// See NOTICE.md at the repo root for the full attribution.
//
// HUD glyph and unit mapping shared by the CarPlay shim (blmjcicarplay) and the
// Android Auto shim (blmjciaapa): the Mazda HUD icon codes, the hu.proto
// TURN_EVENT x TURN_SIDE glyph table, the distance-unit mapping and both
// roundabout exit rules. Until au-0.3.6 the CarPlay HUD sender (hud_send.cpp)
// carried its own byte-identical copy of the enum, table and unit mapping; the
// AA copy lived in blmjciaapa/hud/hud_nav.h. One copy now, locked by the golden
// dump in test/golden/hud_glyph.txt (test/hud_glyph_test.cpp).
//
// Header-only: constexpr data and pure inline functions, no transport coupling
// and no global state. Names stay in the global namespace (as they were in
// hud_nav.h) so the AA sources keep compiling unchanged.

#ifndef LIBPATCH_COMMON_HUD_GLYPH_H
#define LIBPATCH_COMMON_HUD_GLYPH_H

#include <stdint.h>

// === Mazda HUD turn-icon enum =================================
//
// Mirrors `NaviTurns` in reference hud.h. These are the integer
// codes the HUD ECU interprets — the OEM glyph atlas is baked
// into the ECU firmware and is out of our scope. Same numbering
// as the reference, no remapping.
enum MazdaIcon : uint8_t {
    HUD_BLANK              = 0,    // HUD draws nothing (implicit blank; named for the 1.6 map)
    HUD_STRAIGHT            = 1,
    HUD_LEFT                = 2,
    HUD_RIGHT               = 3,
    HUD_SLIGHT_LEFT         = 4,
    HUD_SLIGHT_RIGHT        = 5,
    HUD_UNDER_BRIDGE        = 6,
    HUD_OFF_RAMP_RIGHT      = 7,
    HUD_DESTINATION         = 8,
    HUD_SHARP_RIGHT         = 9,
    HUD_U_TURN_RIGHT        = 10,
    HUD_SHARP_LEFT          = 11,
    HUD_FLAG                = 12,
    HUD_U_TURN_LEFT         = 13,
    HUD_FORK_RIGHT          = 14,
    HUD_FORK_LEFT           = 15,
    HUD_MERGE_LEFT          = 16,
    HUD_MERGE_RIGHT         = 17,
    HUD_EMPTY               = 18,
    // 19 is empty
    HUD_CROSS_RIGHT         = 20,
    HUD_CROSS_LEFT          = 21,
    HUD_MEDIAN_U_TURN_LEFT  = 22,
    HUD_MEDIAN_U_TURN_RIGHT = 23,
    HUD_CAR                 = 24,
    HUD_NO_CAR              = 25,
    // 26..29 are empty
    HUD_OFF_RAMP_LEFT       = 30,
    HUD_T_LEFT              = 31,
    HUD_T_RIGHT             = 32,
    HUD_DESTINATION_LEFT    = 33,
    HUD_DESTINATION_RIGHT   = 34,
    HUD_FLAG_LEFT           = 35,
    HUD_FLAG_RIGHT          = 36,
    // Roundabout exit-glyph banks, 12 directional glyphs each (sector 0 points
    // DOWN, the entry leg). The exit angle picks the sector, see below.
    HUD_ROUNDABOUT_CCW_BASE = 37,   // right-hand traffic (counter-clockwise) 37..48
    HUD_ROUNDABOUT_CW_BASE  = 49,   // left-hand  traffic (clockwise, mirrored) 49..60
};

// === hu.proto turn_event -> Mazda icon ========================
//
// Lookup: kTurnIcons[turn_event][side_index]
//   side_index: 0=LEFT, 1=RIGHT, 2=UNSPECIFIED/STRAIGHT
//
// Indexed by hu.proto NAVTurnMessage.TURN_EVENT (0..19, sparse at
// 15 and 18). A `0` entry means "no glyph" — the HUD draws blank.
// ROUNDABOUT_ENTER_AND_EXIT (13) is handled separately by a roundabout
// rule because the icon depends on exit angle. The CarPlay shim maps iAP2
// maneuvers onto these same event numbers (blmjcicarplay/nav.cpp).
//
// This table is copied verbatim from reference hud.cpp's turns[][]
// (just renamed). The reference table has been validated on real
// cars; do not "improve" it without a road test.
constexpr uint8_t kTurnIcons[20][3] = {
    /*  0 TURN_UNKNOWN                  */ {0, 0, 0},
    /*  1 TURN_DEPART                   */ {HUD_FLAG_LEFT, HUD_FLAG_RIGHT, HUD_FLAG},
    /*  2 TURN_NAME_CHANGE              */ {HUD_STRAIGHT, HUD_STRAIGHT, HUD_STRAIGHT},
    /*  3 TURN_SLIGHT_TURN              */ {HUD_SLIGHT_LEFT, HUD_SLIGHT_RIGHT, HUD_STRAIGHT},
    /*  4 TURN_TURN                     */ {HUD_LEFT, HUD_RIGHT, HUD_STRAIGHT},
    /*  5 TURN_SHARP_TURN               */ {HUD_SHARP_LEFT, HUD_SHARP_RIGHT, HUD_STRAIGHT},
    /*  6 TURN_U_TURN                   */ {HUD_U_TURN_LEFT, HUD_U_TURN_RIGHT, HUD_STRAIGHT},
    /*  7 TURN_ON_RAMP                  */ {HUD_LEFT, HUD_RIGHT, HUD_STRAIGHT},
    /*  8 TURN_OFF_RAMP                 */ {HUD_OFF_RAMP_LEFT, HUD_OFF_RAMP_RIGHT, HUD_STRAIGHT},
    /*  9 TURN_FORK                     */ {HUD_FORK_LEFT, HUD_FORK_RIGHT, HUD_STRAIGHT},
    /* 10 TURN_MERGE                    */ {HUD_MERGE_LEFT, HUD_MERGE_RIGHT, HUD_STRAIGHT},
    /* 11 TURN_ROUNDABOUT_ENTER         */ {0, 0, 0},
    /* 12 TURN_ROUNDABOUT_EXIT          */ {0, 0, 0},
    /* 13 TURN_ROUNDABOUT_ENTER_AND_EXIT*/ {0, 0, 0},  // handled by a roundabout rule
    /* 14 TURN_STRAIGHT                 */ {HUD_STRAIGHT, HUD_STRAIGHT, HUD_STRAIGHT},
    /* 15 unassigned in proto           */ {0, 0, 0},
    /* 16 TURN_FERRY_BOAT               */ {0, 0, 0},
    /* 17 TURN_FERRY_TRAIN              */ {0, 0, 0},
    /* 18 unassigned in proto           */ {0, 0, 0},
    /* 19 TURN_DESTINATION              */ {HUD_DESTINATION_LEFT, HUD_DESTINATION_RIGHT, HUD_DESTINATION},
};

// === Roundabout exit rules ====================================
//
// Both take side_index_lr: 0 = left-hand traffic (bank 49..60), anything else =
// right-hand traffic (bank 37..48). They differ in how the exit angle is read.

// iAP2 exit bearing (0 = straight ahead, + = right / clockwise). Used by CarPlay.
// [AU] Left-hand-traffic fix: the RHT bank's sector index runs counter-clockwise,
// so the bearing maps to d = 180 - bearing; the LHT bank is mirrored and runs
// clockwise, so it needs d = 180 + bearing. Upstream used 180 - bearing for both
// banks, which drew every LHT exit mirrored (left and right swapped, straight
// ahead and U-turn unaffected). Reported and verified on a right-hand-drive CX-5
// (74.00.324 4A N) in https://github.com/ilshyma/mazda-hud-toolkit/issues/1 ;
// the same formula ilshyma ported to source in the withdrawn v2.5. Verified LIVE
// on this car's HUD via /tmp/hudtest (RHT bank: straight(0)->43=UP,
// right(+90)->40=RIGHT, left(270)->46=LEFT, behind(180)->37=DOWN).
inline uint8_t roundabout_icon_iap2(int32_t degrees, int32_t side_index_lr)
{
    const bool lht = (side_index_lr == 0);
    int32_t b = degrees % 360;
    if (b < 0) b += 360;
    int32_t d = (lht ? (180 + b) : (180 - b)) % 360;
    if (d < 0) d += 360;
    // (d+15)/30 rounds to the nearest 30 degree sector; %12 wraps [345,360) to 0.
    const uint8_t sector = static_cast<uint8_t>(((d + 15) / 30) % 12);
    return static_cast<uint8_t>(sector + (lht ? HUD_ROUNDABOUT_CW_BASE : HUD_ROUNDABOUT_CCW_BASE));
}

// Android Auto exit angle: the reference (headunit) formula, sector = round(angle/30)
// on both banks. Used by the AA shim for GAL 1.5 (turn_angle) and GAL 1.6
// (roundabout_exit_angle). AA's angle is how far round the roundabout the exit is,
// in the direction of travel (not iAP2's bearing from straight ahead), so each bank's
// own winding already matches and the LHT bank needs no fix like iAP2's.
// Checked 2026-11-18 in the AA simulator (au/sim/aa, real Google Maps on AA 18,
// Sydney, clockwise): left/1st exit 90 -> 52 LEFT, straight/2nd 180 -> 55 UP,
// right/3rd 270 -> 58 RIGHT, the same glyphs CarPlay draws for those exits; GAL 1.5
// sends the same angles with turn_side=1. Not seen on the physical HUD yet, and
// the RHT (counter-clockwise) bank is untested.
inline uint8_t roundabout_icon_aa(int32_t degrees, int32_t side_index_lr)
{
    int32_t normalized = degrees % 360;
    if (normalized < 0) normalized += 360;
    const uint8_t nearest = static_cast<uint8_t>(((normalized + 15) / 30) % 12);
    return static_cast<uint8_t>(nearest + (side_index_lr == 0 ? HUD_ROUNDABOUT_CW_BASE
                                                             : HUD_ROUNDABOUT_CCW_BASE));
}

// === Turn-icon resolution =====================================
//
// The HUD glyph from the hu.proto turn fields, with the caller's roundabout rule.
//   turn_event - TURN_EVENT (0..19 sparse)
//   turn_side  - TURN_SIDE  (1=L, 2=R, 3=U)
//   turn_angle - degrees (only used for the roundabout exit)
typedef uint8_t (*RoundaboutRule)(int32_t degrees, int32_t side_index_lr);

inline uint32_t turn_icon(uint32_t turn_event, uint32_t turn_side, int32_t turn_angle,
                          RoundaboutRule roundabout)
{
    if (turn_event == 13 /*TURN_ROUNDABOUT_ENTER_AND_EXIT*/) {
        // side_index: 0=left-hand traffic, 1=right-hand. TURN_SIDE (1=L, 2=R, 3=U)
        // to that binary — UNSPECIFIED falls back to right-hand, matching the
        // reference's `side - 1`.
        int32_t side_lr = (turn_side == 1) ? 0 : 1;
        return roundabout(turn_angle, side_lr);
    }
    if (turn_event < 20) {
        int32_t side_idx = static_cast<int32_t>(turn_side) - 1;
        if (side_idx < 0 || side_idx > 2) side_idx = 2;
        return kTurnIcons[turn_event][side_idx];
    }
    return 0;
}

// === Distance-unit enum translation ===========================
//
// hu.proto DISPLAY_DISTANCE_UNIT:
//   1=METERS, 2=KILOMETERS10, 3=KILOMETERS, 4=MILES10,
//   5=MILES,  6=FEET
//
// Mazda HUD (HudDistanceUnit in reference hud.h):
//   1=METERS, 2=MILES, 3=KILOMETERS, 4=YARDS, 5=FEET
//
// The Mazda HUD doesn't distinguish the "rounded > 10" sub-units
// — it always shows one decimal and lets the magnitude speak for
// itself. So KILOMETERS10 and KILOMETERS both map to Mazda
// KILOMETERS, etc. (GAL 1.6 has its own unit enum: aa_to_mazda_unit
// in blmjciaapa/hud/hud_nav16.cpp.)
inline uint8_t map_distance_unit(uint32_t android_unit)
{
    switch (android_unit) {
    case 1: return 1;  // METERS       -> METERS
    case 2: return 3;  // KILOMETERS10 -> KILOMETERS
    case 3: return 3;  // KILOMETERS   -> KILOMETERS
    case 4: return 2;  // MILES10      -> MILES
    case 5: return 2;  // MILES        -> MILES
    case 6: return 5;  // FEET         -> FEET
    default: return 0; // Unknown — HUD will render nothing.
    }
}

#endif // LIBPATCH_COMMON_HUD_GLYPH_H
