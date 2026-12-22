/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * HUD output for CarLife and HiCar, sharing the Android Auto shim's way to the HUD: the same
 * com.NNG.Api.Server.Guidance.GuidanceChangedForHUD signal on the service bus, which
 * the stock navigation service (svcjcinavi) forwards to the HUD, with the same speed
 * sentinel (so the stock speed limit is spliced in), the same street label
 * (common/hud_text.h au_road_label: "To <street>") and the same distance rounding
 * (common/hud_dist.h). Glyphs come from common/hud_glyph.h through
 * common/hud_carlife.h.
 *
 * C interface, for the C probes. Not thread-safe: call from one thread. */
#ifndef CPHUD_AU_HUD_OUT_H
#define CPHUD_AU_HUD_OUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Log sink for one line (no newline); NULL = stderr. */
typedef void (*hud_out_log_fn)(const char *line);

/* Connect to the service bus: bus NULL = $JCI_SERVICE_BUS, else the CMU's
 * unix:path=/tmp/dbus_service_socket. 0 = connected; -1 = no HUD (logged once). */
int hud_out_open(const char *bus, hud_out_log_fn log);

/* One CarLife next-turn message (0x00010030): action 1 start / 2 update / 3 end,
 * the raw nextTurn code, the road name (UTF-8) and the distance to the turn in
 * metres. Sends a frame only when what the HUD shows changes; action 3 blanks. */
void hud_out_carlife(int32_t action, int32_t code, const char *road, int32_t meters);

/* A recognized Mazda glyph and the distance to the next maneuver in metres. */
void hud_out_hicar(int glyph, const char *road, int32_t meters);

/* Blank the HUD (route ended, subscription stopped, phone gone). */
void hud_out_clear(void);

/* Blank and disconnect. */
void hud_out_close(void);

/* Frames sent, for the summary line. */
long hud_out_frames(void);

#ifdef __cplusplus
}
#endif

#endif
