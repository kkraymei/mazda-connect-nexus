/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Render test for libdlgfont.so with the unit's own cairo + FreeType, under qemu-arm:
 *   dlgfont_test <out.png> <size> <text>...
 * draws each text on its own line the way jci-dialog does (toy API: select "Sans",
 * set size, move_to, show_text) and prints the measured widths. Run it with and
 * without LD_PRELOAD=libdlgfont.so and compare (au/hicar/build.sh font). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { double xb, yb, w, h, xa, ya; } ext_t;

int main(int argc, char **argv)
{
    void *h = dlopen("libcairo.so.2", RTLD_NOW | RTLD_GLOBAL);
    void *(*surf)(int, int, int); void *(*create)(void *);
    void (*rgb)(void *, double, double, double); void (*paint)(void *);
    void (*sel)(void *, const char *, int, int); void (*size)(void *, double);
    void (*move)(void *, double, double); void (*show)(void *, const char *);
    void (*ext)(void *, const char *, ext_t *); int (*png)(void *, const char *);
    void (*rect)(void *, double, double, double, double); void (*stroke)(void *);
    void *s, *cr; int i; double y = 10, sz;
    if (argc < 4 || !h) { fprintf(stderr, "usage: dlgfont_test out.png size text...\n"); return 2; }
    /* RTLD_DEFAULT, so a preloaded libdlgfont.so takes the two calls it interposes */
    surf = (void *(*)(int, int, int))dlsym(h, "cairo_image_surface_create");
    create = (void *(*)(void *))dlsym(h, "cairo_create");
    rgb = (void (*)(void *, double, double, double))dlsym(h, "cairo_set_source_rgb");
    paint = (void (*)(void *))dlsym(h, "cairo_paint");
    sel = (void (*)(void *, const char *, int, int))dlsym(RTLD_DEFAULT, "cairo_select_font_face");
    size = (void (*)(void *, double))dlsym(RTLD_DEFAULT, "cairo_set_font_size");
    move = (void (*)(void *, double, double))dlsym(h, "cairo_move_to");
    show = (void (*)(void *, const char *))dlsym(RTLD_DEFAULT, "cairo_show_text");
    ext = (void (*)(void *, const char *, ext_t *))dlsym(RTLD_DEFAULT, "cairo_text_extents");
    png = (int (*)(void *, const char *))dlsym(h, "cairo_surface_write_to_png");
    rect = (void (*)(void *, double, double, double, double))dlsym(h, "cairo_rectangle");
    stroke = (void (*)(void *))dlsym(h, "cairo_stroke");
    if (!surf || !create || !sel || !size || !show || !ext || !png) { fprintf(stderr, "cairo symbols missing\n"); return 2; }
    sz = atof(argv[2]);
    s = surf(0, 800, 60 + (argc - 3) * (int)(sz * 2.2)); cr = create(s);
    rgb(cr, 0.1, 0.1, 0.12); paint(cr); rgb(cr, 1, 1, 1);
    for (i = 3; i < argc; i++) {
        ext_t e;
        sel(cr, "Sans", 0, 0); size(cr, sz);
        ext(cr, argv[i], &e);
        y += sz * 2.0;
        /* centre like jci-dialog, and outline the measured ink box: it must hug the text */
        {
            double x = (800 - e.w) / 2 - e.xb;
            move(cr, x, y); show(cr, argv[i]);
            if (rect && stroke) { rgb(cr, 0.9, 0.3, 0.2); rect(cr, x + e.xb, y + e.yb, e.w, e.h); stroke(cr); rgb(cr, 1, 1, 1); }
        }
        printf("line %d: width %.0f height %.0f\n", i - 2, e.w, e.h);
    }
    return png(s, argv[1]) == 0 ? 0 : 1;
}
