/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Shared by dlgfont.c (fonts, the cairo calls it interposes) and dlgskin.c (the look). */
#ifndef DLGSKIN_H
#define DLGSKIN_H
#include <stddef.h>

typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct _cairo_font_face cairo_font_face_t;
typedef struct { double x_bearing, y_bearing, width, height, x_advance, y_advance; } text_ext_t;

#define HOOK __attribute__((visibility("default")))

/* dlgfont.c: the unit's own fonts */
int dlgfont_load(void);                                        /* 1 = both fonts are usable */
void dlgfont_size(cairo_t *cr, double size);                   /* no scaling */
void dlgfont_show(cairo_t *cr, const char *utf8);
void dlgfont_extents(cairo_t *cr, const char *utf8, text_ext_t *e);

/* dlgskin.c: each returns 1 when the skin took the call, so the stock drawing is left out */
int dlgskin_size(cairo_t *cr, double size);
int dlgskin_text(cairo_t *cr, const char *utf8);
int dlgskin_quiet(cairo_t *cr);
#endif
