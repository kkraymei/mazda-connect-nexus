// SPDX-License-Identifier: AGPL-3.0-or-later
// Roundabout exit glyph selection for the CarPlay HUD bridge.
//
// The rule (iAP2 exit bearing, with the [AU] left-hand-traffic fix) now lives in
// common/hud_glyph.h as roundabout_icon_iap2, next to the Android Auto rule.
// These names stay for hud_send.cpp's history and the host test
// (test/cp_roundabout_test.cpp), which exercises the exact code the shim runs.
#pragma once

#include "common/hud_glyph.h"

#include <cstdint>

namespace cphud {

constexpr uint8_t kRoundaboutBankRht = HUD_ROUNDABOUT_CCW_BASE;   // 37
constexpr uint8_t kRoundaboutBankLht = HUD_ROUNDABOUT_CW_BASE;    // 49

// degrees: exit bearing, any integer (normalised here).
// side_index_lr: 0 = left-hand traffic, anything else = right-hand traffic.
inline uint8_t roundabout_icon(int32_t degrees, int32_t side_index_lr)
{
    return roundabout_icon_iap2(degrees, side_index_lr);
}

}  // namespace cphud
