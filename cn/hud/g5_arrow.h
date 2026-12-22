// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Mazda HUD glyph (common/hud_glyph.h, what every AU source computes) -> G5 HUD
// arrow (the one byte of MCU command 0x725C on the CN Desay SV head unit).
//
// Every phone source of the AU build (CarPlay iAP2, CarLife, HiCar) already
// resolves a maneuver to a Mazda glyph; the CN build keeps that data model and
// only swaps the last step, so a route draws the same on both platforms as far as
// the G5 HUD can show it.
//
// What the G5 HUD can show is narrower than the JCI HUD: the stock navigation
// (app-navi/bin/navi, desai_mazda::updateCenInfo_Hud) only ever sends arrows
// 0, 1, 2, 3, 4, 5, 7, 8, 9 and 11, with 0 for "no arrow", and no street name.
// The meaning of each number below is a working hypothesis (clockwise numbering,
// 1 = straight on; agrees with the CX-5 CarPlay HUD project's table) and has NOT
// been seen on a G5 HUD by this project. Calibrate it on a car with
// `g5hud sweep`, then fix this table or override it per car with arrows.conf
// (g5_hud_load_arrows: lines "<mazda glyph> <g5 arrow>").

#ifndef CPHUD_CN_G5_ARROW_H
#define CPHUD_CN_G5_ARROW_H

#include <stdint.h>

namespace g5 {

enum Arrow : uint8_t {
    kNone        = 0,    // stock navi: hideHUD
    kStraight    = 1,
    kSlightRight = 2,
    kRight       = 3,
    kSharpRight  = 4,
    kUTurn       = 5,
    kSharpLeft   = 6,
    kLeft        = 7,
    kSlightLeft  = 8,
    kRoundabout  = 9,
    kDestination = 10,
    kMaxArrow    = 15,   // highest value g5hud sweep tries
};

constexpr int kGlyphCount = 61;   // Mazda glyphs 0..60 (roundabout banks end at 60)

// Indexed by the Mazda glyph number.
constexpr uint8_t kDefaultArrow[kGlyphCount] = {
    /*  0 BLANK              */ kNone,
    /*  1 STRAIGHT           */ kStraight,
    /*  2 LEFT               */ kLeft,
    /*  3 RIGHT              */ kRight,
    /*  4 SLIGHT_LEFT        */ kSlightLeft,
    /*  5 SLIGHT_RIGHT       */ kSlightRight,
    /*  6 UNDER_BRIDGE       */ kStraight,
    /*  7 OFF_RAMP_RIGHT     */ kSlightRight,
    /*  8 DESTINATION        */ kDestination,
    /*  9 SHARP_RIGHT        */ kSharpRight,
    /* 10 U_TURN_RIGHT       */ kUTurn,
    /* 11 SHARP_LEFT         */ kSharpLeft,
    /* 12 FLAG               */ kStraight,
    /* 13 U_TURN_LEFT        */ kUTurn,
    /* 14 FORK_RIGHT         */ kSlightRight,
    /* 15 FORK_LEFT          */ kSlightLeft,
    /* 16 MERGE_LEFT         */ kSlightLeft,
    /* 17 MERGE_RIGHT        */ kSlightRight,
    /* 18 EMPTY              */ kNone,
    /* 19 (empty)            */ kNone,
    /* 20 CROSS_RIGHT        */ kRight,
    /* 21 CROSS_LEFT         */ kLeft,
    /* 22 MEDIAN_U_TURN_LEFT */ kUTurn,
    /* 23 MEDIAN_U_TURN_RIGHT*/ kUTurn,
    /* 24 CAR                */ kNone,
    /* 25 NO_CAR             */ kNone,
    /* 26..29 (empty)        */ kNone, kNone, kNone, kNone,
    /* 30 OFF_RAMP_LEFT      */ kSlightLeft,
    /* 31 T_LEFT             */ kLeft,
    /* 32 T_RIGHT            */ kRight,
    /* 33 DESTINATION_LEFT   */ kDestination,
    /* 34 DESTINATION_RIGHT  */ kDestination,
    /* 35 FLAG_LEFT          */ kStraight,
    /* 36 FLAG_RIGHT         */ kStraight,
    /* 37..48 roundabout, counter-clockwise bank (right-hand traffic, CN) */
    kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout,
    kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout,
    /* 49..60 roundabout, clockwise bank */
    kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout,
    kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout, kRoundabout,
};

static_assert(sizeof kDefaultArrow == kGlyphCount, "one arrow per Mazda glyph");

}  // namespace g5

#endif  // CPHUD_CN_G5_ARROW_H
