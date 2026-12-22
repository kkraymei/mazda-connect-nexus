// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 KID MIXER-MODER. Extracted from blmjcicarplay/nav.cpp.
#pragma once
#include <stdint.h>

namespace cp_turn {
// hu.proto NAVTurnMessage.TURN_EVENT — used as the hud_send kTurnIcons index.
// (kTurnIcons in hud_send.cpp covers 0..19; 13 = roundabout, handled there by
// roundabout_icon(angle, side).)
constexpr uint32_t EV_DEPART = 1, EV_NAME_CHANGE = 2, EV_SLIGHT = 3, EV_TURN = 4,
                   EV_SHARP = 5, EV_UTURN = 6, EV_ON_RAMP = 7, EV_OFF_RAMP = 8,
                   EV_FORK = 9, EV_MERGE = 10, EV_ROUNDABOUT = 13, EV_STRAIGHT = 14,
                   EV_FERRY = 16, EV_DEST = 19;
constexpr uint32_t SIDE_LEFT = 1, SIDE_RIGHT = 2, SIDE_NONE = 3;

// maneuverType values that describe the CURRENT segment (heading), not a maneuver to
// display. idx 0 is also always such an entry; this catches them at idx >= 1 too.
//   0 NoTurn  5 FollowRoad  11 StartRoute  18 StartRouteWithUTurn
// [2026-06-14] type 3 (StraightAhead) REMOVED from this filter — it IS a real displayed maneuver
// ("Đi thẳng" / go-straight-onto-road-X), the CarPlay map shows it. Filtering it dropped ~18 real
// straights on one drive: the HUD froze on the PREVIOUS turn while the map showed straight, AND the
// imminent count ran one ahead ("sớm 1 nhịp"). Now buffered -> classify default = EV_STRAIGHT.
inline bool is_context_type(uint32_t m)
{
    return m == 0 || m == 5 || m == 11 || m == 18;
}

struct Maneuver {
    uint32_t event;
    uint32_t side;     // 1=LEFT, 2=RIGHT, 3=unspecified
    int32_t  angle;    // roundabout exit angle, normalized [0,360); else 0
    int32_t  number;   // roundabout exit number (1..19); else 0
};

// Map the standard CPManeuverType + junction fields to a HUD turn_event/side/angle.
inline Maneuver classify(uint32_t mtype, uint32_t junctionType,
                  int32_t junctionAngle, uint32_t driveSide)
{
    Maneuver m{EV_STRAIGHT, SIDE_NONE, 0, 0};

    // Roundabout: by maneuverType OR the junctionType flag. The HUD picks a directional
    // glyph from the exit bearing (event 13 -> roundabout_icon(angle, side)).
    bool ra = (junctionType == 1) || mtype == 6 || mtype == 7 || mtype == 19 ||
              (mtype >= 28 && mtype <= 46);
    if (ra) {
        m.event = EV_ROUNDABOUT;
        m.side  = (driveSide == 1) ? SIDE_LEFT : SIDE_RIGHT;   // LHT vs RHT glyph bank
        int32_t a = junctionAngle % 360;
        if (a < 0) a += 360;                                   // hud expects [0,360)
        if (mtype >= 28 && mtype <= 46) m.number = (int32_t)mtype - 27;  // exit N
        // [BUILD-19] junctionAngle now = junctionElementExitAngle@0x346 = the REAL signed exit bearing
        // (0=straight, neg=left/CCW, pos=right/CW), disasm-proven LIVE (0x344 was DEAD: 0/57 roundabouts).
        // The old exit_number*90 synth is REMOVED: it guessed the wrong convention (exit2 -> 180 = backward
        // vs real -45 = slight-left) and would corrupt a real straight-through exit (bearing 0). When Apple
        // leaves 0x346 == 0 the exit is straight -> angle 0 -> base roundabout glyph (correct by convention).
        // NOTE [needs-HUD]: the glyph-bank zero-reference/rotation is still unverified on a physical HUD.
        m.angle = a;
        return m;
    }

    switch (mtype) {
    case 1:  m.event = EV_TURN;   m.side = SIDE_LEFT;  break;  // LeftTurn
    case 2:  m.event = EV_TURN;   m.side = SIDE_RIGHT; break;  // RightTurn
    case 20: m.event = EV_TURN;   m.side = SIDE_LEFT;  break;  // LeftTurnAtEnd
    case 21: m.event = EV_TURN;   m.side = SIDE_RIGHT; break;  // RightTurnAtEnd
    case 47: m.event = EV_SHARP;  m.side = SIDE_LEFT;  break;  // SharpLeft
    case 48: m.event = EV_SHARP;  m.side = SIDE_RIGHT; break;  // SharpRight
    case 49: m.event = EV_SLIGHT; m.side = SIDE_LEFT;  break;  // SlightLeft
    case 50: m.event = EV_SLIGHT; m.side = SIDE_RIGHT; break;  // SlightRight
    case 13: m.event = EV_FORK;   m.side = SIDE_LEFT;  break;  // KeepLeft  (bear/fork)
    case 14: m.event = EV_FORK;   m.side = SIDE_RIGHT; break;  // KeepRight (bear/fork)
    case 51: m.event = EV_FORK;   m.side = SIDE_NONE;  break;  // ChangeHighway
    case 52: m.event = EV_FORK;   m.side = SIDE_LEFT;  break;  // ChangeHighwayLeft
    case 53: m.event = EV_FORK;   m.side = SIDE_RIGHT; break;  // ChangeHighwayRight
    case 4:  m.event = EV_UTURN;  m.side = (driveSide == 1) ? SIDE_RIGHT : SIDE_LEFT; break; // UTurn
    case 26: m.event = EV_UTURN;  m.side = (driveSide == 1) ? SIDE_RIGHT : SIDE_LEFT; break; // UTurnWhenPossible
    case 8:  m.event = EV_OFF_RAMP; m.side = SIDE_NONE;  break; // OffRamp
    case 22: m.event = EV_OFF_RAMP; m.side = SIDE_LEFT;  break; // HighwayOffRampLeft
    case 23: m.event = EV_OFF_RAMP; m.side = SIDE_RIGHT; break; // HighwayOffRampRight
    case 9:  m.event = EV_ON_RAMP;  m.side = SIDE_NONE;  break; // OnRamp
    case 15: case 16: case 17: m.event = EV_FERRY; m.side = SIDE_NONE; break; // Ferry
    case 10: case 12: case 27:  m.event = EV_DEST; m.side = SIDE_NONE;  break; // Arrive*
    case 24: m.event = EV_DEST; m.side = SIDE_LEFT;  break;  // ArriveDestinationLeft
    case 25: m.event = EV_DEST; m.side = SIDE_RIGHT; break;  // ArriveDestinationRight
    // 0/3/5/11/18 = context (also filtered by is_context_type); anything else -> straight
    default: m.event = EV_STRAIGHT; m.side = SIDE_NONE; break;
    }
    return m;
}

} // namespace cp_turn
