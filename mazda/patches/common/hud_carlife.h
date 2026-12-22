// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Baidu CarLife next-turn code (CarlifeNaviNextTurnInfo field 2 "nextTurn",
// message 0x00010030) -> Mazda HUD glyph (common/hud_glyph.h), for the CarLife
// HUD output (au/common/hud_out.cpp). The glyphs and the roundabout rule are the
// ones the CarPlay and Android Auto shims draw, so the HUD looks the same whichever
// phone protocol the route came from.
//
// Baidu publishes no meaning for the codes (the proto and the head-unit library
// guide leave them bare). The table below follows the open-source CarPToCarL
// project, which rebuilt them from a CarLife head-unit APK:
//   - code -> AMap icon, all 74 codes, from the APK's own table (b8/a.smali), with
//     unit tests (raw 7 = left): app/src/main/java/io/github/shaonialife/carptocar/
//     carlife/CarLifeNaviGuide.kt, jjuugk/CarPToCarL PR #39 (Nov 2026);
//   - the Chinese wording of most codes, as the phone shows it (OPPO Car+):
//     media/NavigationDisplay.kt, PR #40 (Nov 2026).
// Where the wording is finer than the AMap icon (keep left, forks, ramps, the
// roundabout exits 69..76), the wording decides. Codes with no wording (45..68)
// follow the AMap icon. Not yet checked against a real CarLife+ route on the car:
// the probe logs every raw code with the phone's road name for that.
//
// Driving side: the AU build is for left-hand traffic (CN overrides it below), so a
// U-turn is drawn to the right and roundabouts use the clockwise bank, through the iAP2 exit-bearing rule
// (0 = straight on, + = to the right) that CarPlay already uses and that was
// checked on a right-hand-drive car.

#ifndef LIBPATCH_COMMON_HUD_CARLIFE_H
#define LIBPATCH_COMMON_HUD_CARLIFE_H

#include "hud_glyph.h"

#include <stdint.h>

namespace hud_carlife {

// Traffic side. The default is the build's (AU: left; the CN build passes
// -DCPHUD_LEFT_HAND_TRAFFIC=0); the HUD output sets it at run time from the stick's
// region (traffic= in hicar.conf -> CPHUD_TRAFFIC, see au/common/hud_out.cpp), so one
// build serves right-hand-drive (AU, NZ, UK, JP: left-hand traffic) and left-hand-drive
// (NA, EU, CN: right-hand traffic) cars. Only the CarLife codes need it: CarPlay and
// Android Auto send the side with every maneuver.
#ifndef CPHUD_LEFT_HAND_TRAFFIC
#define CPHUD_LEFT_HAND_TRAFFIC 1
#endif
inline bool &left_hand_traffic_ref()
{
    static bool v = CPHUD_LEFT_HAND_TRAFFIC != 0;
    return v;
}
inline bool left_hand_traffic() { return left_hand_traffic_ref(); }
inline void set_left_hand_traffic(bool lht) { left_hand_traffic_ref() = lht; }

inline uint8_t u_turn()        { return left_hand_traffic() ? HUD_U_TURN_RIGHT : HUD_U_TURN_LEFT; }
inline uint8_t roundabout(int32_t bearing)
{
    return roundabout_icon_iap2(bearing, left_hand_traffic() ? 0 : 1);
}

// The Mazda HUD glyph for a CarLife nextTurn code; 0 (HUD_BLANK) when the code
// has no arrow (unknown, ferry, or a roundabout entry without its exit).
inline uint8_t turn_icon(int32_t code)
{
    switch (code) {
    case 1:  return HUD_STRAIGHT;            // 直行
    case 2:  return HUD_SLIGHT_RIGHT;        // 向右前方行驶
    case 3:  return HUD_RIGHT;               // 右转
    case 4:  return HUD_SHARP_RIGHT;         // 右后方转弯
    case 5:  return u_turn();                // 掉头
    case 6:  return HUD_SHARP_LEFT;          // 左后方转弯
    case 7:  return HUD_LEFT;                // 左转
    case 8:  return HUD_SLIGHT_LEFT;         // 向左前方行驶
    case 9:  return HUD_BLANK;               // 进入环岛: no exit given; 69..76 carry it
    case 10: return HUD_STRAIGHT;            // 出环岛
    case 11: return HUD_FORK_LEFT;           // 靠左行驶
    case 12: return HUD_FORK_RIGHT;          // 靠右行驶
    case 13: return HUD_MERGE_LEFT;          // 靠左进入主路
    case 14: return HUD_FORK_LEFT;           // 左分叉直行
    case 15: return HUD_MERGE_RIGHT;         // 靠右进入主路
    case 16: return HUD_FORK_RIGHT;          // 右分叉直行
    case 17: return HUD_STRAIGHT;            // 分叉路走中间
    case 18: return HUD_OFF_RAMP_LEFT;       // 靠左驶入辅路
    case 19: return HUD_OFF_RAMP_RIGHT;      // 靠右驶入辅路
    case 20: return HUD_FORK_LEFT;           // 走左侧分叉
    case 21: return HUD_FORK_RIGHT;          // 走右侧分叉
    case 22: return HUD_STRAIGHT;            // 走中间分叉
    case 23: return HUD_FLAG;                // 出发点
    case 24: return HUD_DESTINATION;         // 到达目的地
    case 25: case 26: case 27: case 28:
             return HUD_FLAG;                // 途经点
    case 29: case 30: return HUD_BLANK;      // 进入 / 离开轮渡
    case 31: return HUD_STRAIGHT;            // 经过收费站
    case 32: return HUD_OFF_RAMP_LEFT;       // 靠左直行进入辅路
    case 33: return HUD_OFF_RAMP_RIGHT;      // 靠右直行进入辅路
    case 34: return HUD_FORK_LEFT;           // 靠左直行
    case 35: return HUD_FORK_RIGHT;          // 靠右直行
    case 36: return HUD_FORK_LEFT;           // 左分叉直行
    case 37: return HUD_STRAIGHT;            // 中间分叉直行
    case 38: return HUD_FORK_RIGHT;          // 右分叉直行
    case 39: return HUD_OFF_RAMP_LEFT;       // 走左侧分叉进入辅路
    case 40: return HUD_STRAIGHT;            // 走中间分叉进入辅路
    case 41: return HUD_OFF_RAMP_RIGHT;      // 走右侧分叉进入辅路
    case 42: return HUD_FORK_LEFT;           // 左分叉直行进入辅路
    case 43: return HUD_STRAIGHT;            // 中间分叉直行进入辅路
    case 44: return HUD_FORK_RIGHT;          // 右分叉直行进入辅路
    // 45..68: no wording; the AMap icon of the APK's table
    case 45: case 46: case 47: case 48: case 49:
             return HUD_STRAIGHT;
    case 50: case 60: return HUD_LEFT;
    case 51: case 53: case 54: case 61: return HUD_SLIGHT_LEFT;
    case 52: return HUD_SHARP_LEFT;
    case 55: case 57: case 58: case 62: return HUD_SLIGHT_RIGHT;
    case 56: case 63: return HUD_RIGHT;
    case 59: return HUD_SHARP_RIGHT;
    case 64: case 65: case 66: case 67: case 68:
             return u_turn();
    // roundabout exits, by where the exit lies
    case 69: return roundabout(0);           // 前方驶出环岛
    case 70: return roundabout(-90);         // 左侧驶出环岛
    case 71: return roundabout(-135);        // 左后方驶出环岛
    case 72: return roundabout(-45);         // 左前方驶出环岛
    case 73: return roundabout(90);          // 右侧驶出环岛
    case 74: return roundabout(135);         // 右后方驶出环岛
    case 75: return roundabout(45);          // 右前方驶出环岛
    case 76: return roundabout(180);         // 环岛内掉头
    default: return HUD_BLANK;
    }
}

// action field: 1 = route started, 2 = update, 3 = ended (CarPToCarL PR #39).
constexpr int32_t kActionStart = 1, kActionUpdate = 2, kActionEnd = 3;

}  // namespace hud_carlife

#endif  // LIBPATCH_COMMON_HUD_CARLIFE_H
