// SPDX-License-Identifier: AGPL-3.0-or-later
// HUD output on the CN G5 head unit: see g5_hud.h.
// Freestanding C++ (no exceptions, RTTI or standard library), so the object links
// into C tools and into LD_PRELOAD hooks without pulling a C++ runtime.
#include "g5_hud.h"
#include "g5_arrow.h"
#include "common/hud_dist.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

// SVPRmtParameter as libremote reads it: a vtable pointer it never uses, the
// payload length at +4 and the payload from +5 (SVPRmtAdapter::SendCommand).
struct RmtParameter {
    uint32_t vtable;   // a 32-bit pointer on the head unit; fixed width keeps host tests honest
    uint8_t len;
    uint8_t data[256];
};
static_assert(__builtin_offsetof(RmtParameter, len) == 4, "libremote reads the length at +4");
static_assert(__builtin_offsetof(RmtParameter, data) == 5, "libremote reads the payload at +5");

typedef void (*CtorFn)(void *self);
typedef int (*InitFn)(void *self, unsigned id);
typedef int (*SendFn)(void *self, unsigned short cmd, RmtParameter *param);
typedef int (*ExitFn)(void *self);

const char *const kCtor = "_ZN13SVPRmtAdapterC1Ev";
const char *const kInit = "_ZN13SVPRmtAdapter4InitEj";
const char *const kSend = "_ZN13SVPRmtAdapter11SendCommandEtP15SVPRmtParameter";
const char *const kExit = "_ZN13SVPRmtAdapter4ExitEv";

// navi uses 0x4000; the CX-5 CarPlay HUD project, from another process like us,
// 0x18000. Override with G5_RMT_ID until a car shows which one matters.
const unsigned kDefaultRmtId = 0x18000;

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
g5_log_fn g_log;
g5_send_fn g_test_send;
bool g_open, g_failed;
void *g_lib;
alignas(8) unsigned char g_adapter[256];   // navi allocates 0x34 bytes
SendFn g_send;
ExitFn g_exit;
long g_frames;

uint8_t g_arrow_map[g5::kGlyphCount];
bool g_map_ready;

bool g_have_arrow, g_have_dist, g_have_lanes;
uint8_t g_last_arrow;
uint16_t g_last_dist;
uint8_t g_last_lanes[8];

void say(const char *fmt, ...)
{
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (g_log) g_log(line);
    else fprintf(stderr, "%s\n", line);
}

void map_init()
{
    if (g_map_ready) return;
    memcpy(g_arrow_map, g5::kDefaultArrow, sizeof g_arrow_map);
    g_map_ready = true;
}

bool send(uint16_t cmd, const uint8_t *data, uint8_t len)
{
    if (g_test_send) {
        if (g_test_send(cmd, data, len) != 0) return false;
    } else {
        if (!g_send) return false;
        RmtParameter p;
        memset(&p, 0, sizeof p);
        p.len = len;
        memcpy(p.data, data, len);
        g_send(g_adapter, cmd, &p);
    }
    g_frames++;
    return true;
}

bool load_libremote()
{
    // RTLD_GLOBAL + RTLD_DEFAULT lookups: a preloaded stand-in (tests) wins.
    const char *const names[] = {"libremote.so.1.0.0", "/svp/lib/libremote.so.1.0.0"};
    for (const char *n : names) {
        g_lib = dlopen(n, RTLD_NOW | RTLD_GLOBAL);
        if (g_lib) break;
    }
    if (!g_lib) {
        say("G5 HUD unavailable: libremote: %s", dlerror());
        return false;
    }
    CtorFn ctor = (CtorFn)dlsym(RTLD_DEFAULT, kCtor);
    InitFn init = (InitFn)dlsym(RTLD_DEFAULT, kInit);
    g_send = (SendFn)dlsym(RTLD_DEFAULT, kSend);
    g_exit = (ExitFn)dlsym(RTLD_DEFAULT, kExit);
    if (!ctor || !init || !g_send) {
        say("G5 HUD unavailable: libremote has no SVPRmtAdapter");
        g_send = nullptr;
        return false;
    }
    unsigned id = kDefaultRmtId;
    const char *env = getenv("G5_RMT_ID");
    if (env && *env) id = (unsigned)strtoul(env, nullptr, 0);
    ctor(g_adapter);
    init(g_adapter, id);
    say("G5 HUD on libremote (SVPRmtAdapter id 0x%x)", id);
    return true;
}

void show_locked(uint8_t arrow, uint16_t meters)
{
    if (!g_open) return;
    if (!g_have_arrow || arrow != g_last_arrow) {
        if (send(G5_CMD_HUD_ARROW, &arrow, 1)) {
            g_last_arrow = arrow;
            g_have_arrow = true;
        }
    }
    if (!g_have_dist || meters != g_last_dist) {
        const uint8_t le[2] = {uint8_t(meters & 0xff), uint8_t(meters >> 8)};
        if (send(G5_CMD_HUD_DISTANCE, le, 2)) {
            g_last_dist = meters;
            g_have_dist = true;
        }
    }
}

void lanes_locked(const uint8_t *lanes8)
{
    uint8_t l[8] = {0};
    if (lanes8) memcpy(l, lanes8, 8);
    if (!g_open) return;
    if (g_have_lanes && memcmp(l, g_last_lanes, 8) == 0) return;
    if (send(G5_CMD_HUD_LANE, l, 8)) {
        memcpy(g_last_lanes, l, 8);
        g_have_lanes = true;
    }
}

struct Lock {
    Lock() { pthread_mutex_lock(&g_mu); }
    ~Lock() { pthread_mutex_unlock(&g_mu); }
};

}  // namespace

extern "C" void g5_hud_set_sender(g5_send_fn send)
{
    Lock l;
    g_test_send = send;
}

extern "C" int g5_hud_open(g5_log_fn log)
{
    Lock l;
    g_log = log;
    map_init();
    if (g_open) return 0;
    if (g_failed) return -1;
    if (!g_test_send && !load_libremote()) {
        g_failed = true;
        return -1;
    }
    g_open = true;
    g_have_arrow = g_have_dist = g_have_lanes = false;
    const uint8_t zero = 0;
    send(G5_CMD_HUD_INIT, &zero, 1);
    return 0;
}

extern "C" uint16_t g5_hud_meters(int32_t m)
{
    if (m <= 0) return 0;
    if (m >= 65000) return 65000;
    if (m >= 10000) return uint16_t((m + 500) / 1000 * 1000);   // 10 km and up: whole km
    // G5 takes raw metres, even when the shared display value is in km.
    int32_t x10;
    uint8_t unit;
    meters_to_hud(m, &x10, &unit);
    return uint16_t(unit == 3 ? x10 * 100 : x10 / 10);
}

extern "C" uint8_t g5_arrow_for_glyph(unsigned glyph)
{
    Lock l;
    map_init();
    return glyph < unsigned(g5::kGlyphCount) ? g_arrow_map[glyph] : 0;
}

extern "C" void g5_hud_show(uint8_t arrow, int32_t meters)
{
    Lock l;
    show_locked(arrow, g5_hud_meters(meters));
}

extern "C" void g5_hud_show_glyph(unsigned glyph, int32_t meters)
{
    uint8_t a = g5_arrow_for_glyph(glyph);
    Lock l;
    // No arrow means nothing to show: blank the distance too, as hideHUD does.
    show_locked(a, a ? g5_hud_meters(meters) : 0);
}

extern "C" void g5_hud_lanes(const uint8_t *lanes8)
{
    Lock l;
    lanes_locked(lanes8);
}

extern "C" void g5_hud_clear(void)
{
    Lock l;
    show_locked(0, 0);
    lanes_locked(nullptr);
}

extern "C" void g5_hud_close(void)
{
    Lock l;
    if (!g_open) return;
    show_locked(0, 0);
    lanes_locked(nullptr);
    if (g_exit && !g_test_send) g_exit(g_adapter);
    g_open = false;
}

extern "C" long g5_hud_frames(void)
{
    Lock l;
    return g_frames;
}

extern "C" int g5_hud_load_arrows(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    Lock l;
    map_init();
    int applied = 0;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        unsigned glyph, arrow;
        if (sscanf(line, "%u %u", &glyph, &arrow) == 2 && glyph < unsigned(g5::kGlyphCount) && arrow <= 255) {
            g_arrow_map[glyph] = uint8_t(arrow);
            applied++;
        }
    }
    fclose(f);
    say("G5 HUD arrows: %d override(s) from %s", applied, path);
    return applied;
}
