// SPDX-License-Identifier: AGPL-3.0-or-later
// Host unit tests for the CN G5 HUD output: frame encoding, change-only sending,
// distance quantization, the glyph -> arrow table, per-car overrides and the
// CarLife path through the AU hud_out interface (right-hand traffic).
#include "../hud/g5_hud.h"
#include "../hud/g5_arrow.h"
#include "../../au/common/hud_out.h"
#include "common/hud_carlife.h"

#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

struct Sent { uint16_t cmd; uint8_t len; uint8_t data[8]; };
static Sent g_sent[64];
static int g_n;

static int capture(uint16_t cmd, const uint8_t *d, uint8_t len)
{
    if (g_n < 64) {
        g_sent[g_n].cmd = cmd;
        g_sent[g_n].len = len;
        memcpy(g_sent[g_n].data, d, len < 8 ? len : 8);
        g_n++;
    }
    return 0;
}

static void reset() { g_n = 0; }
static bool is(int i, uint16_t cmd, int len, int b0 = -1, int b1 = -1)
{
    return i < g_n && g_sent[i].cmd == cmd && g_sent[i].len == len && (b0 < 0 || g_sent[i].data[0] == b0) &&
           (b1 < 0 || g_sent[i].data[1] == b1);
}

static void quiet(const char *) {}

int main()
{
    // Quantization: as-is close in, AU steps further out, whole km from 10 km.
    CHECK(g5_hud_meters(-5) == 0);
    CHECK(g5_hud_meters(0) == 0);
    CHECK(g5_hud_meters(19) == 19);
    CHECK(g5_hud_meters(22) == 20);
    CHECK(g5_hud_meters(23) == 25);
    CHECK(g5_hud_meters(104) == 100);
    CHECK(g5_hud_meters(105) == 110);
    CHECK(g5_hud_meters(352) == 350);
    CHECK(g5_hud_meters(355) == 360);
    CHECK(g5_hud_meters(524) == 500);
    CHECK(g5_hud_meters(525) == 550);
    CHECK(g5_hud_meters(974) == 950);
    CHECK(g5_hud_meters(975) == 1000);
    CHECK(g5_hud_meters(1249) == 1200);
    CHECK(g5_hud_meters(1250) == 1300);
    CHECK(g5_hud_meters(12600) == 13000);
    CHECK(g5_hud_meters(2000000) == 65000);

    // Table: the turns every source produces map to distinct arrows.
    CHECK(g5_arrow_for_glyph(HUD_STRAIGHT) == g5::kStraight);
    CHECK(g5_arrow_for_glyph(HUD_LEFT) == g5::kLeft);
    CHECK(g5_arrow_for_glyph(HUD_RIGHT) == g5::kRight);
    CHECK(g5_arrow_for_glyph(HUD_U_TURN_LEFT) == g5::kUTurn);
    CHECK(g5_arrow_for_glyph(HUD_DESTINATION) == g5::kDestination);
    CHECK(g5_arrow_for_glyph(HUD_ROUNDABOUT_CCW_BASE + 6) == g5::kRoundabout);
    CHECK(g5_arrow_for_glyph(HUD_BLANK) == g5::kNone);
    CHECK(g5_arrow_for_glyph(200) == 0);

    // CN drives on the right: CarLife's U-turn is the left one, roundabouts the CCW bank.
    CHECK(hud_carlife::turn_icon(5) == HUD_U_TURN_LEFT);
    CHECK(hud_carlife::turn_icon(73) >= HUD_ROUNDABOUT_CCW_BASE && hud_carlife::turn_icon(73) < HUD_ROUNDABOUT_CW_BASE);

    g5_hud_set_sender(capture);
    CHECK(hud_out_open(nullptr, quiet) == 0);
    CHECK(is(0, G5_CMD_HUD_INIT, 1, 0));                       // channel opened once

    reset();
    hud_out_carlife(hud_carlife::kActionStart, 7, "长安街", 352);   // left in 352 m
    CHECK(g_n == 2 && is(0, G5_CMD_HUD_ARROW, 1, g5::kLeft) && is(1, G5_CMD_HUD_DISTANCE, 2, 350 & 0xff, 350 >> 8));

    reset();
    hud_out_carlife(hud_carlife::kActionUpdate, 7, "长安街", 346);  // same shown figure: nothing
    CHECK(g_n == 0);

    reset();
    hud_out_carlife(hud_carlife::kActionUpdate, 7, "长安街", 1490); // only the distance changed
    CHECK(g_n == 1 && is(0, G5_CMD_HUD_DISTANCE, 2, 1500 & 0xff, 1500 >> 8));

    reset();
    hud_out_carlife(hud_carlife::kActionUpdate, 9, "", 80);         // roundabout entry: no arrow
    CHECK(g_n == 2 && is(0, G5_CMD_HUD_ARROW, 1, 0) && is(1, G5_CMD_HUD_DISTANCE, 2, 0, 0));

    reset();
    hud_out_carlife(hud_carlife::kActionUpdate, 24, "", 40);        // destination
    CHECK(is(0, G5_CMD_HUD_ARROW, 1, g5::kDestination) && is(1, G5_CMD_HUD_DISTANCE, 2, 40, 0));

    reset();
    hud_out_carlife(hud_carlife::kActionEnd, 24, "", 0);            // route ended: blank all
    CHECK(g_n == 3 && is(0, G5_CMD_HUD_ARROW, 1, 0) && is(1, G5_CMD_HUD_DISTANCE, 2, 0, 0) &&
          is(2, G5_CMD_HUD_LANE, 8, 0, 0));

    reset();
    hud_out_clear();                                                // already blank
    CHECK(g_n == 0);

    // Per-car override file.
    FILE *f = fopen("arrows-test.conf", "w");
    fputs("# test\n2 11   # left -> 11\nbad line\n99 3\n", f);
    fclose(f);
    CHECK(g5_hud_load_arrows("arrows-test.conf") == 1);
    CHECK(g5_arrow_for_glyph(HUD_LEFT) == 11);
    remove("arrows-test.conf");
    CHECK(g5_hud_load_arrows("no-such-file.conf") == -1);

    reset();
    hud_out_hicar(HUD_LEFT, "", 120);
    CHECK(is(0, G5_CMD_HUD_ARROW, 1, 11) && is(1, G5_CMD_HUD_DISTANCE, 2, 120, 0));

    reset();
    hud_out_close();
    CHECK(g_n == 2 && is(0, G5_CMD_HUD_ARROW, 1, 0) && is(1, G5_CMD_HUD_DISTANCE, 2, 0, 0));  // lanes already blank
    CHECK(hud_out_frames() == 1 + 2 + 1 + 2 + 2 + 3 + 2 + 2);

    printf("%s (%d failure(s))\n", g_fail ? "FAILED" : "host tests passed", g_fail);
    return g_fail ? 1 : 0;
}
