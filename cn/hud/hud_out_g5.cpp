// SPDX-License-Identifier: AGPL-3.0-or-later
// The AU HUD output interface (product/au/common/hud_out.h) on the CN G5 HUD, so
// the CarLife and HiCar code written for AU can drive the G5 HUD unchanged: the
// turn is resolved to a Mazda glyph exactly as on AU (common/hud_carlife.h, built
// here for right-hand traffic) and only the last step differs (g5_hud.h).
// The G5 HUD has no street name, so the road is ignored.
#include "../../au/common/hud_out.h"
#include "g5_hud.h"

#include "common/hud_carlife.h"

#include <stdlib.h>
#include <string.h>


static hud_out_log_fn g_log;

static void log_line(const char *line)
{
    if (g_log) g_log(line);
}

extern "C" int hud_out_open(const char *bus, hud_out_log_fn log)
{
    (void)bus;   // no service bus on the G5
    g_log = log;
    // China drives on the right; CPHUD_TRAFFIC=left overrides (Hong Kong / Macau cars).
    const char *t = getenv("CPHUD_TRAFFIC");
    hud_carlife::set_left_hand_traffic(t && !strcmp(t, "left"));
    if (g5_hud_open(log ? log_line : nullptr) != 0) return -1;
    // Reopening for a new turn must not overwrite a live USB calibration.
    static bool loaded;
    if (!loaded) {
        const char *a = getenv("CPHUD_ARROWS");
        if (a && *a) g5_hud_load_arrows(a);
        else if (g5_hud_load_arrows("/storage/data/cphud-cn/arrows.conf") < 0)
            g5_hud_load_arrows("/svp/cphud-cn/arrows.conf");
        loaded = true;
    }
    return 0;
}

extern "C" void hud_out_carlife(int32_t action, int32_t code, const char *road, int32_t meters)
{
    (void)road;
    if (action == hud_carlife::kActionEnd) {
        g5_hud_clear();
        return;
    }
    g5_hud_show_glyph(hud_carlife::turn_icon(code), meters);
}

extern "C" void hud_out_hicar(int glyph, const char *road, int32_t meters)
{
    (void)road;
    g5_hud_show_glyph(glyph < 0 ? 0u : unsigned(glyph), meters);
}

extern "C" void hud_out_clear(void) { g5_hud_clear(); }
extern "C" void hud_out_close(void) { g5_hud_close(); }
extern "C" long hud_out_frames(void) { return g5_hud_frames(); }
