/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * libdlgfont.so: readable, Chinese-capable text for /jci/tools/jci-dialog (this file) and the
 * gauge's look (dlgskin.c). It is preloaded only into the dialogs our own scripts show: the
 * sticks' (usb/dlg.sh) and the resident HiCar's (say.sh). The unit's own dialogs keep theirs.
 *
 * Why: jci-dialog draws with cairo's toy text API, cairo_select_font_face("Sans"). The
 * unit's cairo has FreeType but no fontconfig, so "Sans" resolves to cairo's built-in
 * stroke font: thin, ASCII only. Chinese shows as boxes.
 *
 * What: the unit's own fonts, the way its HMI pairs them. Its CJK fonts
 * (/jci/fonts/MYingHei*, TC-SC-J-K*) have no Latin letters, and its Latin font
 * (Tipperary) has no CJK. Each string is therefore cut into runs:
 *   ASCII runs     -> CPHUD_DLG_LATIN, default /jci/fonts/TipperaryBold.ttf
 *   other runs     -> CPHUD_DLG_FONT,  default /jci/fonts/MYingHeiBold18030C.ttf
 * cairo_show_text draws run after run (cairo moves the current point by each run's
 * advance) and cairo_text_extents adds the runs up, so jci-dialog, which centres its
 * lines with cairo_text_extents, measures exactly what is drawn.
 * cairo_set_font_size multiplies the size by CPHUD_DLG_SCALE (default 1.15: the real fonts are already larger than the stroke font).
 * If either font cannot be loaded, every call passes through unchanged.
 *
 * CPHUD_DLGFONT_SELFTEST=1: the constructor loads both fonts and exits at once
 * (0 and "dlgfont ok" on stdout = usable, 3 = not), so start.sh can choose Chinese or English text before the
 * first dialog appears.
 */
#define _GNU_SOURCE
#include "dlgskin.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *g_latin, *g_cjk;            /* cairo_font_face_t*, once loaded */
static int g_tried, g_ok;

static void *sym(void **lib, const char *name, const char *libname)
{
    void *p = dlsym(RTLD_DEFAULT, name);
    if (!p && libname) {
        if (!*lib) *lib = dlopen(libname, RTLD_NOW | RTLD_GLOBAL);
        if (*lib) p = dlsym(*lib, name);
    }
    return p;
}

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

int dlgfont_load(void)
{
    static void *ft_h, *cairo_h;
    int (*ft_init)(void **);
    int (*ft_new)(void *, const char *, long, void **);
    cairo_font_face_t *(*mk)(void *, int);
    void *lib = NULL, *lf = NULL, *cf = NULL;
    if (g_tried) return g_ok;
    g_tried = 1;
    ft_init = (int (*)(void **))sym(&ft_h, "FT_Init_FreeType", "libfreetype.so.6");
    ft_new = (int (*)(void *, const char *, long, void **))sym(&ft_h, "FT_New_Face", "libfreetype.so.6");
    mk = (cairo_font_face_t *(*)(void *, int))sym(&cairo_h, "cairo_ft_font_face_create_for_ft_face", "libcairo.so.2");
    if (!ft_init || !ft_new || !mk || ft_init(&lib) != 0) return 0;
    if (ft_new(lib, env_or("CPHUD_DLG_LATIN", "/jci/fonts/TipperaryBold.ttf"), 0, &lf) != 0 &&
        ft_new(lib, "/jci/fonts/Tipperary.ttf", 0, &lf) != 0) return 0;
    if (ft_new(lib, env_or("CPHUD_DLG_FONT", "/jci/fonts/MYingHeiBold18030C.ttf"), 0, &cf) != 0 &&
        ft_new(lib, "/jci/fonts/MYingHei_18030-H_C.ttf", 0, &cf) != 0) return 0;
    g_latin = mk(lf, 0);
    g_cjk = mk(cf, 0);
    g_ok = g_latin && g_cjk;
    return g_ok;
}

static double scale(void)
{
    double v = atof(env_or("CPHUD_DLG_SCALE", "1.15"));
    return v > 0.5 && v < 3.0 ? v : 1.15;
}

__attribute__((constructor)) static void selftest(void)
{
    if (!getenv("CPHUD_DLGFONT_SELFTEST")) return;
    if (!dlgfont_load()) _exit(3);
    _exit(write(1, "dlgfont ok\n", 11) == 11 ? 0 : 3);
}

static void set_face(cairo_t *cr, void *face)
{
    static void (*f)(cairo_t *, cairo_font_face_t *);
    if (!f) f = (void (*)(cairo_t *, cairo_font_face_t *))dlsym(RTLD_DEFAULT, "cairo_set_font_face");
    if (f) f(cr, face);
}

void dlgfont_size(cairo_t *cr, double size)
{
    static void (*real)(cairo_t *, double);
    if (!real) real = (void (*)(cairo_t *, double))dlsym(RTLD_NEXT, "cairo_set_font_size");
    if (real) real(cr, size);
}

/* Length of the run starting at s: ASCII bytes, or whole non-ASCII UTF-8 characters. */
static size_t run_len(const unsigned char *s, int *ascii)
{
    size_t n = 0;
    *ascii = s[0] < 0x80;
    while (s[n]) {
        if ((s[n] < 0x80) != *ascii) break;
        if (*ascii) { n++; continue; }
        n++;
        while ((s[n] & 0xc0) == 0x80) n++;      /* continuation bytes */
    }
    return n;
}

HOOK void cairo_select_font_face(cairo_t *cr, const char *family, int slant, int weight)
{
    static void (*real)(cairo_t *, const char *, int, int);
    if (dlgskin_quiet(cr)) return;
    if (dlgfont_load()) { set_face(cr, g_latin); return; }
    if (!real) real = (void (*)(cairo_t *, const char *, int, int))dlsym(RTLD_NEXT, "cairo_select_font_face");
    if (real) real(cr, family, slant, weight);
}

HOOK void cairo_set_font_size(cairo_t *cr, double size)
{
    if (!dlgskin_size(cr, size)) dlgfont_size(cr, dlgfont_load() ? size * scale() : size);
}

void dlgfont_show(cairo_t *cr, const char *utf8)
{
    static void (*real)(cairo_t *, const char *);
    const unsigned char *s = (const unsigned char *)utf8;
    char buf[512];
    if (!real) real = (void (*)(cairo_t *, const char *))dlsym(RTLD_NEXT, "cairo_show_text");
    if (!real) return;
    if (!utf8 || !dlgfont_load()) { real(cr, utf8); return; }
    while (*s) {
        int ascii; size_t n = run_len(s, &ascii);
        if (n >= sizeof buf) n = sizeof buf - 1;
        memcpy(buf, s, n); buf[n] = 0;
        set_face(cr, ascii ? g_latin : g_cjk);
        real(cr, buf);                            /* advances the current point */
        s += n;
    }
    set_face(cr, g_latin);
}

HOOK void cairo_show_text(cairo_t *cr, const char *utf8)
{
    if (!dlgskin_text(cr, utf8)) dlgfont_show(cr, utf8);
}

void dlgfont_extents(cairo_t *cr, const char *utf8, text_ext_t *e)
{
    static void (*real)(cairo_t *, const char *, text_ext_t *);
    const unsigned char *s = (const unsigned char *)utf8;
    double x = 0, top = 0, bottom = 0, left = 0, right = 0;
    int first = 1;
    char buf[512];
    if (!real) real = (void (*)(cairo_t *, const char *, text_ext_t *))dlsym(RTLD_NEXT, "cairo_text_extents");
    if (!real) return;
    if (!utf8 || !dlgfont_load()) { real(cr, utf8, e); return; }
    memset(e, 0, sizeof *e);
    while (*s) {
        int ascii; size_t n = run_len(s, &ascii);
        text_ext_t r;
        if (n >= sizeof buf) n = sizeof buf - 1;
        memcpy(buf, s, n); buf[n] = 0;
        set_face(cr, ascii ? g_latin : g_cjk);
        real(cr, buf, &r);
        if (r.width > 0 || r.height > 0) {        /* ink box of this run, in line coordinates */
            double l = x + r.x_bearing, rt = l + r.width, t = r.y_bearing, b = r.y_bearing + r.height;
            if (first) { left = l; right = rt; top = t; bottom = b; first = 0; }
            else { if (l < left) left = l; if (rt > right) right = rt; if (t < top) top = t; if (b > bottom) bottom = b; }
        }
        x += r.x_advance;
        e->y_advance += r.y_advance;
        s += n;
    }
    set_face(cr, g_latin);
    e->x_bearing = left; e->y_bearing = top;
    e->width = right - left; e->height = bottom - top;
    e->x_advance = x;
}

HOOK void cairo_text_extents(cairo_t *cr, const char *utf8, text_ext_t *e)
{
    if (dlgskin_quiet(cr)) memset(e, 0, sizeof *e);      /* the skin measures for itself */
    else dlgfont_extents(cr, utf8, e);
}
