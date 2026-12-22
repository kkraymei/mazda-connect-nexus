// SPDX-License-Identifier: AGPL-3.0-or-later
// HUD street-strip text for an Android Auto road name. One function for both
// guidance paths of the blmjciaapa shim, GAL 1.5 (hud_tx_next_turn) and GAL 1.6
// (nav16_on_guidance), so they apply the same rules. Through au-0.3.6 only the
// 1.5 path did; with use_protocol_v1_6 = true a Chinese phone's "驶向<road>"
// reached the HUD unchanged (found in au/sim/aa, 2026-11-18).
//
// Header-only and free of libpatch_config so the host test (test/hud_text_test)
// can call it; hud.cpp passes the two config keys.
//   street_au  (hud_street_au) [AU 0.3.5]: the AU CarPlay strip rules
//     (common/hud_text.h). A phone set to Chinese sends CJK the HUD font lacks;
//     drop it, keep the Latin road name and show "To <road>". Nothing left -> " "
//     (an empty strip draws garbage on the HUD).
//   else fold_latin (hud_fold_latin): fold HUD-unrenderable precomposed Latin
//     letters (Latin Extended Additional, U+1E00..U+1EFF) to their base forms so
//     accented street names show legibly instead of gapping. Only ever shrinks.
// dst is always terminated (dst_sz >= 2); road may not be NULL.

#ifndef LIBPATCH_BLMJCIAAPA_HUD_STRIP_H
#define LIBPATCH_BLMJCIAAPA_HUD_STRIP_H

#include "translit.h"
#include "common/hud_text.h"
#include "common/string_safe.h"

#include <stddef.h>

namespace hud_strip {

inline void road_text(const char *road, char *dst, size_t dst_sz, bool street_au, bool fold_latin)
{
    if (street_au) {
        if (hud_text::au_road_label(road, dst, dst_sz) == 0) { dst[0] = ' '; dst[1] = '\0'; }
        return;
    }
    libpatch::copy_utf8_truncated(dst, dst_sz, road);
    if (fold_latin) hud_translit::fold(dst);
}

}  // namespace hud_strip

#endif  // LIBPATCH_BLMJCIAAPA_HUD_STRIP_H
