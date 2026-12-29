/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The gauge's look (au/ui/design/analog.html, FC / FD) for /jci/tools/jci-dialog, part of
 * libdlgfont.so.
 *
 * jci-dialog has no colours to set: it draws a black 680x354 window with white lines and text,
 * the same for --info, --warning and --error, and it draws all of it again on every frame:
 *   size 36, the title; size 24, up to five lines; size 36, one to three button labels.
 * The skin keeps those strings instead of drawing them and paints its own window when jci-dialog
 * calls cairo_destroy. The buffer is never cleared, so later frames draw nothing at all.
 *
 * The buttons stay where jci-dialog looks for the touch: y 296-353, split in 1, 2 or 3 equal
 * parts (its limits are x 340, and x 226 and 452). The window is opaque (XRGB8888).
 *
 * CPHUD_DLG_SKIN=fc (default) | fd | off. If a cairo call is missing or the drawing ends in an
 * error, the buffer is cleared and the next frame is the stock one.
 */
#define _GNU_SOURCE
#include "dlgskin.h"
#include <ctype.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define W 680
#define H 354
#define BTN_Y 294
#define TEXT 256
#define LINES 8

static struct {
    cairo_t *(*create)(cairo_surface_t *);
    void (*destroy)(cairo_t *);
    int (*status)(cairo_t *);
    int (*width)(cairo_surface_t *);
    int (*height)(cairo_surface_t *);
    int (*stride)(cairo_surface_t *);
    unsigned char *(*data)(cairo_surface_t *);
    void (*flush)(cairo_surface_t *);
    void (*rgba)(cairo_t *, double, double, double, double);
    void (*rgb)(cairo_t *, double, double, double);
    void (*move)(cairo_t *, double, double);
    void (*line)(cairo_t *, double, double);
    void (*arc)(cairo_t *, double, double, double, double, double);
    void (*rect)(cairo_t *, double, double, double, double);
    void (*close)(cairo_t *);
    void (*fill)(cairo_t *);
    void (*fill_keep)(cairo_t *);
    void (*stroke)(cairo_t *);
    void (*lw)(cairo_t *, double);
    void (*cap)(cairo_t *, int);
    void (*clip)(cairo_t *);
    void (*save)(cairo_t *);
    void (*restore)(cairo_t *);
    void (*paint)(cairo_t *);
} c;

typedef struct { unsigned bg, face, rim, grid, title, text, code, off, on_accent, info, warn, err, ok, ask; } theme_t;
static const theme_t FC = { 0x10090d, 0x200e13, 0xed3028, 0xed3028, 0xfff1d8, 0xfff1d8, 0xffda49, 0x86333a, 0x14090c,
                            0xff941f, 0xffda49, 0xff2946, 0x52f698, 0xff6542 };
static const theme_t FD = { 0xffffff, 0xe6f1f7, 0x47a6da, 0x47a6da, 0x125886, 0x17394f, 0xae5600, 0x90b9d4, 0xffffff,
                            0x125886, 0xae5600, 0xc51d42, 0x0b7a4b, 0x125886 };
static const theme_t *th;

enum { K_INFO, K_WARN, K_ERR, K_OK, K_ASK };
static const char *const KIND_ZH[] = { "通知", "警告", "異常", "完成", "確認" };
static const char *const KIND_EN[] = { "INFO", "WARNING", "ERROR", "COMPLETE", "SELECT" };

static int g_state;                     /* 0 = not looked yet, 1 = on, -1 = off */
static cairo_surface_t *g_surf, *g_done;  /* being recorded; already painted */
static cairo_t *g_cr;
static int g_paint, g_bigs, g_nbody, g_nbtn;
static double g_size;
static char g_title[TEXT], g_body[LINES][TEXT], g_btn[3][TEXT];

static int ready(void)
{
    const char *v;
    if (g_state) return g_state > 0;
    g_state = -1;
#define GET(f, n) if (!(*(void **)&c.f = dlsym(RTLD_NEXT, "cairo_" n))) return 0
    GET(create, "create"); GET(destroy, "destroy");      /* also needed when the skin is off */
    GET(status, "status"); GET(width, "image_surface_get_width"); GET(height, "image_surface_get_height");
    GET(stride, "image_surface_get_stride"); GET(data, "image_surface_get_data"); GET(flush, "surface_flush");
    GET(rgba, "set_source_rgba"); GET(rgb, "set_source_rgb"); GET(move, "move_to"); GET(line, "line_to");
    GET(arc, "arc"); GET(rect, "rectangle"); GET(close, "close_path"); GET(fill, "fill");
    GET(fill_keep, "fill_preserve"); GET(stroke, "stroke"); GET(lw, "set_line_width"); GET(cap, "set_line_cap");
    GET(clip, "clip"); GET(save, "save"); GET(restore, "restore"); GET(paint, "paint");
#undef GET
    v = getenv("CPHUD_DLG_SKIN");
    if (v && !strcmp(v, "off")) return 0;
    th = v && !strcmp(v, "fd") ? &FD : &FC;
    if (dlgfont_load()) g_state = 1;
    return g_state > 0;
}

/* ---- drawing ---- */

static void col(cairo_t *cr, unsigned rgb, double a)
{
    c.rgba(cr, (rgb >> 16 & 255) / 255.0, (rgb >> 8 & 255) / 255.0, (rgb & 255) / 255.0, a);
}

static void poly(cairo_t *cr, const double *p, int n)
{
    int i;
    c.move(cr, p[0], p[1]);
    for (i = 1; i < n; i++) c.line(cr, p[2 * i], p[2 * i + 1]);
    c.close(cr);
}

static void hexagon(cairo_t *cr, double x, double y, double r)    /* flat top */
{
    double h = r * 0.866, p[12] = { x - r, y, x - r / 2, y - h, x + r / 2, y - h, x + r, y, x + r / 2, y + h, x - r / 2, y + h };
    poly(cr, p, 6);
}

/* diagonal warning stripes inside a box that leans like the title plate */
static void hatch(cairo_t *cr, double x0, double y0, double x1, double y1, double lean, unsigned rgb, double a)
{
    double p[8] = { x0 + lean, y0, x1 + lean, y0, x1, y1, x0, y1 }, x;
    c.save(cr);
    poly(cr, p, 4); c.clip(cr);
    col(cr, rgb, a); c.lw(cr, 7);
    for (x = x0 - (y1 - y0); x < x1 + (y1 - y0) + lean; x += 16) { c.move(cr, x, y1 + 2); c.line(cr, x + (y1 - y0) + 4, y0 - 2); }
    c.stroke(cr);
    c.restore(cr);
}

static double width(cairo_t *cr, const char *s)
{
    text_ext_t e;
    dlgfont_extents(cr, s, &e);
    return e.x_advance;
}

static void text(cairo_t *cr, double x, double y, const char *s) { c.move(cr, x, y); dlgfont_show(cr, s); }

/* the largest size from <size> down at which s is no wider than max */
static double fit(cairo_t *cr, const char *s, double size, double max)
{
    dlgfont_size(cr, size);
    while (size > 14 && width(cr, s) > max) { size -= 1; dlgfont_size(cr, size); }
    return size;
}

static int char_len(const char *s) { int n = 1; while ((s[n] & 0xc0) == 0x80) n++; return n; }

/* Breaks one line at spaces, or next to any Chinese character. Returns the number of rows (at most
 * max; -1 = does not fit). */
static int wrap(cairo_t *cr, const char *s, double maxw, char out[][TEXT], int max)
{
    int rows = 0;
    while (*s == ' ') s++;
    if (!*s) { if (max < 1) return -1; out[0][0] = 0; return 1; }
    while (*s) {
        size_t n = 0, brk = 0;
        char t[TEXT];
        if (rows >= max) return -1;
        while (s[n]) {
            size_t k = char_len(s + n);
            if (n && (s[n] == ' ' || (s[n] & 0x80) || (s[n - 1] & 0x80))) brk = n;
            memcpy(t, s, n + k); t[n + k] = 0;
            if (n && width(cr, t) > maxw) { n = brk ? brk : n; break; }
            n += k;
        }
        memcpy(out[rows], s, n); out[rows][n] = 0;
        rows++;
        s += n;
        while (*s == ' ') s++;
    }
    return rows;
}

static int is_code(const char *s)       /* a line with a pairing code: six digits or more in a row */
{
    int n = 0;
    for (; *s; s++) if ((n = isdigit((unsigned char)*s) ? n + 1 : 0) >= 6) return 1;
    return 0;
}

static int has(const char *s, const char *const *w)
{
    for (; *w; w++) if (strcasestr(s, *w)) return 1;
    return 0;
}

/* The scripts call every note --info, so the kind is read from the words. */
static int kind_of(void)
{
    static const char *const err[] = { "error", "failed", "did not", "cannot", "错误", "失败", NULL };
    static const char *const warn[] = { "will be ", "installing", "removing", "skipped", "stopped", "stay parked", "请拔出", "关闭", NULL };
    static const char *const ok[] = { "ok.", "done", "ready", "saved", "installed.", "removed.", "成功", NULL };
    char all[LINES * (TEXT + 1)] = "";
    int i;
    if (g_nbtn > 1) return K_ASK;
    for (i = 0; i < g_nbody; i++) { strcat(all, g_body[i]); strcat(all, " "); }
    return has(all, err) ? K_ERR : has(all, warn) ? K_WARN : has(all, ok) ? K_OK : K_INFO;
}

static void symbol(cairo_t *cr, int kind, double x, double y)
{
    c.cap(cr, 1); c.lw(cr, 9);
    switch (kind) {
    case K_ERR:
        c.move(cr, x - 17, y - 17); c.line(cr, x + 17, y + 17);
        c.move(cr, x + 17, y - 17); c.line(cr, x - 17, y + 17); break;
    case K_OK:
        c.move(cr, x - 20, y + 1); c.line(cr, x - 6, y + 16); c.line(cr, x + 21, y - 15); break;
    case K_WARN:
        c.move(cr, x, y - 23); c.line(cr, x, y + 5); c.move(cr, x, y + 21); c.line(cr, x, y + 21.1); break;
    case K_ASK:
        c.arc(cr, x, y - 10, 13, -3.0, 1.0); c.line(cr, x, y + 9); c.move(cr, x, y + 25); c.line(cr, x, y + 25.1); break;
    default:
        c.move(cr, x, y - 21); c.line(cr, x, y - 20.9); c.move(cr, x, y - 4); c.line(cr, x, y + 22); break;
    }
    c.stroke(cr);
    c.cap(cr, 0);
}

static void background(cairo_t *cr)
{
    int i, j;
    col(cr, th->bg, 1); c.paint(cr);
    c.save(cr);
    c.rect(cr, 8, 62, W - 16, BTN_Y - 64); c.clip(cr);
    col(cr, th->grid, 0.13); c.lw(cr, 1);
    for (i = 0; i < 17; i++)
        for (j = 0; j < 6; j++) hexagon(cr, 26 + i * 42, 66 + j * 48.5 + (i & 1) * 24.25, 26);
    c.stroke(cr);
    c.restore(cr);
}

static void frame(cairo_t *cr, unsigned accent)
{
    static const double p[] = { 24, 6, W - 6, 6, W - 6, H - 24, W - 24, H - 6, 6, H - 6, 6, 24 };
    static const double t[] = { 24, 6, 356, 6, 326, 60, 6, 60, 6, 24 };
    int i;
    /* title plate, separator */
    poly(cr, t, 5); col(cr, th->face, 1); c.fill(cr);
    col(cr, accent, 1); c.rect(cr, 6, 58, W - 12, 3); c.fill(cr);
    for (i = 0; i < 12; i++) c.rect(cr, 160 + i * 42, 61, 2, i % 3 ? 4 : 8);
    col(cr, accent, 0.75); c.fill(cr);
    hatch(cr, 336, 12, 480, 52, 22, accent, 0.9);
    /* the rim glows like the gauge's */
    poly(cr, p, 6); col(cr, th->rim, 0.16); c.lw(cr, 11); c.stroke(cr);
    poly(cr, p, 6); col(cr, th->rim, 0.32); c.lw(cr, 6); c.stroke(cr);
    poly(cr, p, 6); col(cr, th->rim, 1); c.lw(cr, 2); c.stroke(cr);
}

static void header(cairo_t *cr, int kind, unsigned accent)
{
    double zw;
    col(cr, accent, 1); c.rect(cr, 20, 20, 6, 28); c.fill(cr);
    fit(cr, g_title, 26, 280);
    col(cr, th->title, 1); text(cr, 36, 43, g_title);
    dlgfont_size(cr, 34); zw = width(cr, KIND_ZH[kind]);
    col(cr, accent, 1); text(cr, W - 24 - zw, 46, KIND_ZH[kind]);
    dlgfont_size(cr, 14);
    text(cr, W - 34 - zw - width(cr, KIND_EN[kind]), 46, KIND_EN[kind]);
}

static void body(cairo_t *cr, int kind, unsigned accent)
{
    static const double sizes[] = { 30, 28, 26, 24, 22, 20, 18 };
    static char rows[12][TEXT];
    const double x = 162, maxw = W - 24 - x, cy = 178;
    char line_of[12];
    double size = 18, h, y;
    int n = 0, i, k, least = 0, pass;
    unsigned s;
    hexagon(cr, 88, cy, 56); col(cr, accent, 0.14); c.fill_keep(cr); col(cr, accent, 1); c.lw(cr, 4); c.stroke(cr);
    hexagon(cr, 88, cy, 46); col(cr, accent, 0.55); c.lw(cr, 1.5); c.stroke(cr);
    col(cr, accent, 1); symbol(cr, kind, 88, cy);
    /* The largest size that fits; but a size down to 26 that saves a row is better than a stray word.
     * Pass 0 only counts the rows at 26. */
    for (pass = 0, s = 2; s < sizeof sizes / sizeof *sizes; s++) {
        size = sizes[s]; n = 0; h = 0;
        for (i = 0; i < g_nbody; i++) {
            int code = is_code(g_body[i]);
            dlgfont_size(cr, code ? size * 1.7 : size);
            k = wrap(cr, g_body[i], maxw, rows + n, 12 - n);
            if (k < 0) { h = 1e9; break; }
            h += k * size * (code ? 2.2 : 1.42);
            while (k--) line_of[n++] = i;
        }
        if (!pass) { pass = 1; least = h <= 210 ? n : 0; s = (unsigned)-1; continue; }
        if (h <= 210 && (!least || n <= least || size <= 26)) break;
    }
    if (h > 210) h = 210;                 /* smallest size and still too long: the end is cut */
    y = cy - h / 2;
    for (i = 0; i < n; i++) {
        int code = is_code(g_body[(int)line_of[i]]);
        double z = code ? size * 1.7 : size, pitch = size * (code ? 2.2 : 1.42);
        if (y + pitch > BTN_Y) break;
        dlgfont_size(cr, z);
        /* the first line says what happened, the others what to do or details */
        col(cr, code ? th->code : line_of[i] == 0 && g_nbody > 1 ? accent : th->text, 1);
        text(cr, x, y + pitch / 2 + z * 0.35, rows[i]);
        y += pitch;
    }
}

static void buttons(cairo_t *cr, unsigned accent)
{
    double cell = (double)W / g_nbtn;
    int i;
    col(cr, th->off, 1); c.rect(cr, 6, BTN_Y - 4, W - 12, 1.5); c.fill(cr);
    for (i = 0; i < g_nbtn; i++) {
        double x0 = i * cell + (i ? 8 : 18), x1 = (i + 1) * cell - (i == g_nbtn - 1 ? 18 : 8), y0 = BTN_Y + 3, y1 = H - 14;
        if (g_nbtn == 1) {                /* a note: a short button, the whole strip takes the touch */
            hatch(cr, 20, y0 + 8, 226, y1 - 8, 12, th->off, 0.8);
            hatch(cr, 442, y0 + 8, 648, y1 - 8, 12, th->off, 0.8);
            x0 = 236; x1 = 444;
        }
        {
            double p[8] = { x0 + 14, y0, x1, y0, x1 - 14, y1, x0, y1 };
            poly(cr, p, 4);
            if (i == 0) { col(cr, accent, 1); c.fill(cr); }
            else { col(cr, th->face, 1); c.fill_keep(cr); col(cr, accent, 1); c.lw(cr, 2); c.stroke(cr); }
        }
        fit(cr, g_btn[i], 27, x1 - x0 - 40);
        col(cr, i ? th->text : th->on_accent, 1);
        text(cr, (x0 + x1 - width(cr, g_btn[i])) / 2, (y0 + y1) / 2 + 9.5, g_btn[i]);
    }
}

static int paint_skin(cairo_t *cr)
{
    int kind = kind_of();
    unsigned accent = kind == K_INFO ? th->info : kind == K_WARN ? th->warn : kind == K_ERR ? th->err : kind == K_OK ? th->ok : th->ask;
    if (g_nbtn < 1) return 0;
    background(cr);
    frame(cr, accent);
    header(cr, kind, accent);
    body(cr, kind, accent);
    buttons(cr, accent);
    return c.status(cr) == 0;
}

/* ---- recording ---- */

/* jci-dialog cuts a line after 63 bytes, maybe inside a character, and cairo refuses broken UTF-8 */
static void keep(char *dst, const char *src)
{
    size_t n = 0;
    while (src && *src && *src != '\n' && n < TEXT - 5) {
        unsigned char b = *src;
        int k = b < 0x80 ? 1 : (b & 0xe0) == 0xc0 ? 2 : (b & 0xf0) == 0xe0 ? 3 : (b & 0xf8) == 0xf0 ? 4 : 0, i;
        for (i = 1; i < k; i++) if ((src[i] & 0xc0) != 0x80) k = 0;
        if (k) { memcpy(dst + n, src, k); n += k; src += k; }
        else src++;
    }
    dst[n] = 0;
}

int dlgskin_quiet(cairo_t *cr) { return g_cr && cr == g_cr; }

int dlgskin_size(cairo_t *cr, double size)
{
    if (!dlgskin_quiet(cr)) return 0;
    if (size > 30 && g_size <= 30) g_bigs++;     /* 1 = the title, 2 = the buttons */
    g_size = size;
    return 1;
}

int dlgskin_text(cairo_t *cr, const char *utf8)
{
    if (!dlgskin_quiet(cr)) return 0;
    if (!g_paint) return 1;
    if (g_size <= 30) {
        /* jci-dialog breaks lines at a backslash and an n only; HiCar's notes hold real newlines */
        while (utf8 && g_nbody < LINES) {
            keep(g_body[g_nbody++], utf8);
            if ((utf8 = strchr(utf8, '\n'))) utf8++;
        }
    }
    else if (g_bigs == 1 && !g_title[0] && !g_nbtn) keep(g_title, utf8);
    else if (g_nbtn < 3) keep(g_btn[g_nbtn++], utf8);
    return 1;
}

HOOK cairo_t *cairo_create(cairo_surface_t *s)
{
    int on = ready();
    cairo_t *cr = c.create ? c.create(s) : NULL;
    if (on && cr && s && c.width(s) == W && c.height(s) == H && c.data(s)) {
        g_cr = cr; g_surf = s; g_paint = s != g_done;
        g_bigs = g_nbody = g_nbtn = 0; g_size = 0; g_title[0] = 0;
    }
    return cr;
}

HOOK void cairo_destroy(cairo_t *cr)
{
    ready();
    if (dlgskin_quiet(cr)) {
        g_cr = NULL;
        if (g_paint) {
            if (paint_skin(cr)) g_done = g_surf;
            else {
                c.flush(g_surf);
                memset(c.data(g_surf), 0, (size_t)c.stride(g_surf) * H);
                g_state = -1;
            }
        }
    }
    if (c.destroy) c.destroy(cr);
}

/* The rest of the stock drawing: left out while the skin records, passed on otherwise. */
#define PASS(name, params, args) \
    HOOK void name params { static void (*real) params; if (dlgskin_quiet(cr)) return; \
        if (!real) *(void **)&real = dlsym(RTLD_NEXT, #name); \
        if (real) real args; }
PASS(cairo_move_to, (cairo_t *cr, double x, double y), (cr, x, y))
PASS(cairo_rectangle, (cairo_t *cr, double x, double y, double w, double h), (cr, x, y, w, h))
PASS(cairo_set_line_width, (cairo_t *cr, double w), (cr, w))
PASS(cairo_set_source_rgb, (cairo_t *cr, double r, double g, double b), (cr, r, g, b))
PASS(cairo_stroke, (cairo_t *cr), (cr))
