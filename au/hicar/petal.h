/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef HICAR_PETAL_H
#define HICAR_PETAL_H
#include <stdint.h>
#include <stddef.h>

/* Numeric values checked against hud_glyph.h in hud_out.cpp. */
enum petal_icon {
    PETAL_UNKNOWN = 0, PETAL_STRAIGHT = 1, PETAL_LEFT = 2, PETAL_RIGHT = 3,
    PETAL_SLIGHT_LEFT = 4, PETAL_SLIGHT_RIGHT = 5, PETAL_SHARP_RIGHT = 9,
    PETAL_U_TURN_RIGHT = 10, PETAL_SHARP_LEFT = 11, PETAL_U_TURN_LEFT = 13
};
int petal_icon_png(const uint8_t *png, size_t n);
typedef struct {
    int glyph, meters;
    char road[256];
    const char *reason; /* constant diagnostic label, never phone text */
    size_t image_bytes;
    uint16_t rows[16];
} petal_turn;
/* 1 = instruction, 0 = remove/incomplete/unsupported, -1 = invalid. */
int petal_parse(const uint8_t *data, size_t n, petal_turn *turn);
#endif
