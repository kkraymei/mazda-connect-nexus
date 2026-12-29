// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Adapted from headunit (https://github.com/Trevelopment/headunit),
// licensed under GNU AGPL v3.
// See NOTICE.md at the repo root for the full attribution.
//
// HUD navigation mapping for the Android Auto shim — the transport-agnostic
// translation between Android Auto nav fields and the Mazda HUD ECU's own
// encodings. Both HUD transports (vbs_tx and svcnavi_tx) need exactly the same
// glyph table and unit mapping (svcjcinavi forwards dirIcon and distUnit
// straight through as the HUD frame's nextManeuverInfo and distanceUnit, so the
// codes are identical on both paths).
//
// The enum, the turn table, the unit mapping and both roundabout rules live in
// common/hud_glyph.h, shared with the CarPlay shim. This header only binds the
// Android Auto roundabout rule (roundabout_icon_aa) to the names the AA sources use.

#ifndef LIBPATCH_BLMJCIAAPA_HUD_NAV_H
#define LIBPATCH_BLMJCIAAPA_HUD_NAV_H

#include "common/hud_glyph.h"

#include <stdint.h>

// Roundabout exit icon for an Android Auto exit angle (common/hud_glyph.h).
inline uint8_t roundabout_icon(int32_t degrees, int32_t side_index_lr)
{
    return roundabout_icon_aa(degrees, side_index_lr);
}

// HUD glyph from the GAL 1.5 turn fields (TURN_EVENT, TURN_SIDE, turn_angle).
inline uint32_t compute_turn_icon(uint32_t turn_event, uint32_t turn_side,
                                  int32_t turn_angle)
{
    return turn_icon(turn_event, turn_side, turn_angle, roundabout_icon_aa);
}

#endif // LIBPATCH_BLMJCIAAPA_HUD_NAV_H
