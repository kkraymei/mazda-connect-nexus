/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * HUD output on the CN Desay SV G5 head unit (KD5J/KD5T-31-042.1, DRA7, glibc 2.15).
 *
 * The G5 has no JCI service bus and no svcjcinavi: the stock navigation app
 * (app-navi/bin/navi, class SVPCanService) drives the HUD with MCU commands
 * through /svp/lib/libremote.so (SVPRmtAdapter::SendCommand), which devicemgr
 * passes over SPI to the MCU and on to the CAN bus. Recovered from navi's code:
 *
 *   0x7262  1 byte 0x00          sent once when the HUD channel is opened
 *   0x725C  1 byte arrow         0 = no arrow (see g5_arrow.h)
 *   0x725E  2 bytes metres       little-endian uint16, distance to the maneuver
 *   0x725D  8 bytes lanes        all zero = no lanes (byte meaning not known yet)
 *
 * libremote frames a command as [hi&7, hi, lo, len+1, 0, payload...].
 * There is no street-name command. libremote is opened at run time (dlopen) so
 * a missing library only disables the HUD, and so tests can replace it.
 *
 * Thread-safe (one mutex). C interface so the C tools and the C++ hooks share it. */
#ifndef CPHUD_CN_G5_HUD_H
#define CPHUD_CN_G5_HUD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G5_CMD_HUD_ARROW    0x725C
#define G5_CMD_HUD_LANE     0x725D
#define G5_CMD_HUD_DISTANCE 0x725E
#define G5_CMD_HUD_INIT     0x7262

/* Log sink for one line (no newline); NULL = stderr. */
typedef void (*g5_log_fn)(const char *line);

/* Replaces libremote (tests). Return 0 when sent. */
typedef int (*g5_send_fn)(uint16_t cmd, const uint8_t *data, uint8_t len);
void g5_hud_set_sender(g5_send_fn send);

/* Open the HUD channel: load libremote, create the adapter, send 0x7262.
 * 0 = ready; -1 = no HUD (logged once, later calls do nothing). */
int g5_hud_open(g5_log_fn log);

/* Show an arrow and the distance to it. Sends only what changed. */
void g5_hud_show(uint8_t arrow, int32_t meters);

/* Show a Mazda glyph (common/hud_glyph.h) through the arrow table. */
void g5_hud_show_glyph(unsigned mazda_glyph, int32_t meters);

/* Raw lane bytes (8), for calibration; NULL = all zero. */
void g5_hud_lanes(const uint8_t *lanes8);

/* No arrow, no distance, no lanes (what the stock hideHUD sends). */
void g5_hud_clear(void);

/* Clear and release libremote. */
void g5_hud_close(void);

long g5_hud_frames(void);

/* The G5 arrow for a Mazda glyph (table + overrides); 0 for unknown glyphs. */
uint8_t g5_arrow_for_glyph(unsigned mazda_glyph);

/* Per-car overrides: lines "<mazda glyph> <g5 arrow>", '#' comments.
 * Returns how many entries were applied, -1 when the file cannot be read. */
int g5_hud_load_arrows(const char *path);

/* Metres as sent: quantized so the HUD is only re-sent when the shown figure
 * would change (shared metric steps, whole km from 10 km, capped at 65 km). */
uint16_t g5_hud_meters(int32_t meters);

#ifdef __cplusplus
}
#endif

#endif
