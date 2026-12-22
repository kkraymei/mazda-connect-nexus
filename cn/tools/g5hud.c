/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * g5hud: drive the CN G5 HUD by hand, for calibration on a parked car and for
 * replay tests (product/cn/test). Runs on the head unit (/svp/app/cphud-cn/g5hud)
 * or under qemu-arm with the G5 root.
 *
 *   g5hud libs                      load libremote and its dependencies, send nothing
 *   g5hud init                      open the HUD channel (0x7262)
 *   g5hud show <arrow> <metres>     raw G5 arrow and distance
 *   g5hud glyph <mazda> <metres>    a Mazda glyph through the arrow table
 *   g5hud carlife <action> <code> <metres>   a CarLife next-turn message
 *   g5hud lanes <b0> ... <b7>       raw lane bytes
 *   g5hud clear                     no arrow, distance or lanes
 *   g5hud sweep [s] [from] [to]     arrow n with n*100 m, s seconds each (default 3, 0..15)
 *   g5hud replay <file>             lines of the commands above, plus "sleep <ms>"
 *
 * -a <arrows.conf> loads per-car arrow overrides first. */
#include "../hud/g5_hud.h"
#include "../../au/common/hud_out.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void log_line(const char *line) { printf("%s\n", line); fflush(stdout); }

static int usage(void)
{
    fprintf(stderr, "usage: g5hud [-a arrows.conf] libs|init|show|glyph|carlife|lanes|clear|sweep|replay ...\n");
    return 2;
}

static int need_hud(void)
{
    if (hud_out_open(NULL, log_line) != 0) {
        fprintf(stderr, "g5hud: no HUD (libremote missing?)\n");
        return -1;
    }
    return 0;
}

static int libs(void)
{
    static const char *const syms[] = {
        "_ZN13SVPRmtAdapterC1Ev", "_ZN13SVPRmtAdapter4InitEj",
        "_ZN13SVPRmtAdapter11SendCommandEtP15SVPRmtParameter", "_ZN13SVPRmtAdapter4ExitEv",
    };
    void *h = dlopen("libremote.so.1.0.0", RTLD_NOW | RTLD_GLOBAL);
    if (!h) h = dlopen("/svp/lib/libremote.so.1.0.0", RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        printf("libremote: %s\n", dlerror());
        return 1;
    }
    int missing = 0;
    for (unsigned i = 0; i < sizeof syms / sizeof syms[0]; i++) {
        void *p = dlsym(h, syms[i]);
        printf("%s %s\n", p ? "ok     " : "MISSING", syms[i]);
        if (!p) missing++;
    }
    return missing ? 1 : 0;
}

/* One command; argv[0] is its name. Returns 0, or 2 for a bad command. */
static int run(int argc, char **argv)
{
    const char *c = argv[0];
    if (!strcmp(c, "sleep") && argc == 2) {
        usleep((useconds_t)atoi(argv[1]) * 1000);
        return 0;
    }
    if (need_hud() != 0) return 1;
    if (!strcmp(c, "init") && argc == 1) return 0;
    if (!strcmp(c, "show") && argc == 3) { g5_hud_show((uint8_t)atoi(argv[1]), atoi(argv[2])); return 0; }
    if (!strcmp(c, "glyph") && argc == 3) { g5_hud_show_glyph((unsigned)atoi(argv[1]), atoi(argv[2])); return 0; }
    if (!strcmp(c, "carlife") && argc == 4) { hud_out_carlife(atoi(argv[1]), atoi(argv[2]), "", atoi(argv[3])); return 0; }
    if (!strcmp(c, "clear") && argc == 1) { hud_out_clear(); return 0; }
    if (!strcmp(c, "lanes") && argc == 9) {
        uint8_t l[8];
        for (int i = 0; i < 8; i++) l[i] = (uint8_t)strtoul(argv[1 + i], NULL, 0);
        g5_hud_lanes(l);
        return 0;
    }
    if (!strcmp(c, "sweep") && argc <= 4) {
        int s = argc > 1 ? atoi(argv[1]) : 3, from = argc > 2 ? atoi(argv[2]) : 0, to = argc > 3 ? atoi(argv[3]) : 15;
        for (int a = from; a <= to; a++) {
            printf("arrow %d (distance %d m)\n", a, a * 100);
            fflush(stdout);
            g5_hud_show((uint8_t)a, a * 100);
            if (s > 0) sleep((unsigned)s);
        }
        hud_out_clear();
        return 0;
    }
    return 2;
}

static int replay(const char *path)
{
    FILE *f = strcmp(path, "-") ? fopen(path, "r") : stdin;
    if (!f) { perror(path); return 1; }
    char line[256];
    int n = 0, rc = 0;
    while (fgets(line, sizeof line, f)) {
        n++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *argv[12];
        int argc = 0;
        for (char *t = strtok(line, " \t\r\n"); t && argc < 12; t = strtok(NULL, " \t\r\n")) argv[argc++] = t;
        if (!argc) continue;
        int r = run(argc, argv);
        if (r) { fprintf(stderr, "%s:%d: bad line\n", path, n); rc = 1; }
    }
    if (f != stdin) fclose(f);
    return rc;
}

int main(int argc, char **argv)
{
    int i = 1;
    const char *arrows = NULL;
    if (i + 1 < argc && !strcmp(argv[i], "-a")) { arrows = argv[i + 1]; i += 2; }
    if (i >= argc) return usage();
    if (!strcmp(argv[i], "libs")) return libs();
    if (arrows) {
        if (need_hud() != 0) return 1;
        if (g5_hud_load_arrows(arrows) < 0) { perror(arrows); return 1; }
    }
    int rc;
    if (!strcmp(argv[i], "replay") && argc - i == 2) rc = replay(argv[i + 1]);
    else rc = run(argc - i, argv + i);
    if (rc == 2) return usage();
    printf("frames %ld\n", g5_hud_frames());
    return rc;
}
