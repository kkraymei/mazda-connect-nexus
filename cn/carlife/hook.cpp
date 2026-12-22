// SPDX-License-Identifier: AGPL-3.0-or-later
//
// libcphud-cn-carlife.so: CarLife turn-by-turn on the CN G5 HUD.
// LD_PRELOADed into /svp/bin/carlifeservice (see product/cn/install).
//
// The stock G5 receives CarLife's next-turn message (CarlifeNaviNextTurnInfo,
// the same 0x00010030 message the AU CarLife probe reads) in carlifeservice,
// which only forwards it to the apps as OnHUDChanged; the navi app's listener for
// it is the empty default, so nothing reaches the HUD. carlifeservice registers
// its handler through the CarLife vehicle library:
//
//   CCarLifeLibH::CCarLifeLib::cmdRegisterNaviNextTurnInfo(void (*)(NaviNextTurnInfo *))
//
// called through the PLT, so this library interposes it, keeps the stock handler
// and registers a wrapper that sends the turn to the HUD (AU's CarLife table, then
// the G5 arrow) before calling the stock handler unchanged.
//
// NaviNextTurnInfo, as carlifeservice's handler (CCmdCarLifeManager::
// cmdNaviNextTurnInfo) reads it: +0 action, +4 nextTurn, +8 roadName (GCC 4.x
// copy-on-write std::string = one pointer to the characters), +12 totalDistance,
// +16 remainDistance, +20 time.
//
// The HUD is blanked when the route ends (action 3), when the CarLife library
// reports a connection exception, and when no turn has come for
// CPHUD_CARLIFE_STALE_S seconds (default 30; the phone repeats the turn while a
// route runs).
//
// Calibration without a shell (the G5 runs nothing from a USB stick): for three
// minutes after carlifeservice starts, the hook looks for a stick with a
// cphud-cn folder. If it holds arrows.conf, that file is copied to
// /storage/data/cphud-cn/arrows.conf (the writable partition; /svp is read-only)
// and used from then on. If it holds sweep.txt, the HUD shows arrow n with n*100 m
// for n = 0..15, a few seconds each (the number in sweep.txt, default 4), then
// blanks; the log on the stick records the order, and sweep.txt is renamed
// sweep.done so the next start does not repeat it.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include "../hud/g5_hud.h"
#include "../../au/common/hud_out.h"
#include "common/hud_carlife.h"

#include <dlfcn.h>
#include <errno.h>   // program_invocation_short_name
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace {

struct NaviNextTurnInfo {
    int32_t action;
    int32_t next_turn;
    const char *road;   // std::string (COW): pointer to the characters
    int32_t total;
    int32_t remain;
    int32_t time;
};
static_assert(__builtin_offsetof(NaviNextTurnInfo, total) == 12, "carlifeservice reads total at +12");
static_assert(__builtin_offsetof(NaviNextTurnInfo, remain) == 16, "carlifeservice reads remain at +16");

typedef void (*TurnCb)(NaviNextTurnInfo *);
typedef void (*ExcCb)(void *);
typedef int (*RegTurnFn)(void *self, TurnCb cb);
typedef int (*RegExcFn)(void *self, ExcCb cb);

const char *const kRegTurn = "_ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterNaviNextTurnInfoEPFvPN11CommonUtilH16NaviNextTurnInfoEE";
const char *const kRegExc  = "_ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterConnectExceptionEPFvPN11CommonUtilH16ConnectExceptionEE";

TurnCb g_stock_turn;
ExcCb g_stock_exc;
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
bool g_hud_tried, g_hud_ok, g_shown, g_watch_started;
bool g_turn_seen;   // never resume calibration over navigation in this process
time_t g_last_turn;
int g_stale_s = 30;
FILE *g_log;

time_t now_s()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

// Log to the USB stick when one with a cphud-cn folder is in, else /tmp (RAM).
void open_log()
{
    if (g_log) return;
    const char *const dirs[] = {"/media/hub_usbstorage0/cphud-cn/logs", "/media/hub_usbstorage1/cphud-cn/logs"};
    char path[160];
    for (const char *d : dirs) {
        struct stat st;
        if (stat(d, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(path, sizeof path, "%s/carlife-hud-%d.log", d, (int)getpid());
            g_log = fopen(path, "a");
            if (g_log) return;
        }
    }
    g_log = fopen("/tmp/cphud-cn-carlife.log", "a");
}

void log_line(const char *line)
{
    open_log();
    if (!g_log) return;
    if (ftell(g_log) > 512 * 1024) return;   // RAM log: stop, do not fill /tmp
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    fprintf(g_log, "%ld.%03ld %s\n", (long)ts.tv_sec, ts.tv_nsec / 1000000, line);
    fflush(g_log);
}

void say(const char *fmt, ...)
{
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log_line(line);
}

const char *const kSavedArrows = "/storage/data/cphud-cn/arrows.conf";

// Caller holds g_mu.
bool hud_ready()
{
    if (!g_hud_tried) {
        g_hud_tried = true;
        const char *s = getenv("CPHUD_CARLIFE_STALE_S");
        if (s && atoi(s) > 0) g_stale_s = atoi(s);
        g_hud_ok = hud_out_open(nullptr, log_line) == 0;
    }
    return g_hud_ok;
}

bool copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in) return false;
    char tmp[200];
    snprintf(tmp, sizeof tmp, "%s.new", to);
    FILE *out = fopen(tmp, "wb");
    bool ok = out != nullptr;
    char buf[4096];
    size_t n, total = 0;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) {
        total += n;
        ok = total <= 64 * 1024 && fwrite(buf, 1, n, out) == n;
    }
    fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (ok) ok = rename(tmp, to) == 0;
    if (!ok) remove(tmp);
    return ok;
}

// The calibration stick (see the top of this file). Runs on its own thread.
void *usb_calibration(void *)
{
    const char *const dirs[] = {"/media/hub_usbstorage0/cphud-cn", "/media/hub_usbstorage1/cphud-cn"};
    const char *env = getenv("CPHUD_USB_DIR");   // tests
    int wait_s = env && *env ? 5 : 180;
    for (int t = 0; t < wait_s; t++) {
        for (int i = env && *env ? -1 : 0; i < 2; i++) {
            const char *d = i < 0 ? env : dirs[i];
            char p[200];
            struct stat st;
            if (stat(d, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            pthread_mutex_lock(&g_mu);
            bool ok = hud_ready();
            snprintf(p, sizeof p, "%s/arrows.conf", d);
            if (ok && stat(p, &st) == 0) {
                mkdir("/storage/data/cphud-cn", 0755);
                bool saved = copy_file(p, kSavedArrows);
                say("arrows.conf from the stick %s", saved ? "saved to /storage/data/cphud-cn" : "could not be saved");
                g5_hud_load_arrows(saved ? kSavedArrows : p);
            }
            pthread_mutex_unlock(&g_mu);
            snprintf(p, sizeof p, "%s/sweep.txt", d);
            FILE *f = ok ? fopen(p, "r") : nullptr;
            if (f) {
                int s = 4;
                if (fscanf(f, "%d", &s) != 1 || s < 1 || s > 30) s = 4;
                fclose(f);
                say("arrow sweep: arrow n with n*100 m, %d s each", s);
                for (int a = 0; a <= 16; a++) {
                    pthread_mutex_lock(&g_mu);
                    if (g_turn_seen) {
                        pthread_mutex_unlock(&g_mu);
                        say("arrow sweep cancelled by navigation");
                        return nullptr;
                    }
                    if (a == 16) {
                        hud_out_clear();
                        pthread_mutex_unlock(&g_mu);
                        break;
                    }
                    g5_hud_show((uint8_t)a, a * 100);
                    pthread_mutex_unlock(&g_mu);
                    say("sweep arrow %d (%d m)", a, a * 100);
                    sleep((unsigned)s);
                }
                char done[200];
                snprintf(done, sizeof done, "%s/sweep.done", d);
                rename(p, done);
                say("arrow sweep done");
            }
            return nullptr;   // one stick per start
        }
        sleep(1);
    }
    return nullptr;
}

// argv[0]'s name (procguard and cgexec exec the service by name), or the kernel's
// comm; under qemu-arm only the first is the guest program.
bool is_carlifeservice()
{
    const char *want = getenv("CPHUD_HOOK_COMM");   // tests run a stand-in
    if (!want || !*want) want = "carlifeservice";
    if (program_invocation_short_name && strcmp(program_invocation_short_name, want) == 0) return true;
    char comm[32] = "";
    int fd = open("/proc/self/comm", O_RDONLY);
    if (fd < 0) return false;
    ssize_t n = read(fd, comm, sizeof comm - 1);
    close(fd);
    if (n <= 0) return false;
    comm[n] = 0;
    if (comm[n - 1] == '\n') comm[n - 1] = 0;
    return strncmp(comm, want, 15) == 0;   // comm is cut to 15 characters
}

// procguard and cgexec inherit LD_PRELOAD too; only carlifeservice starts the thread.
__attribute__((constructor)) void hook_start()
{
    if (!is_carlifeservice()) return;
    pthread_t t;
    if (pthread_create(&t, nullptr, usb_calibration, nullptr) == 0) pthread_detach(t);
}

void *watch(void *)
{
    for (;;) {
        sleep(1);
        pthread_mutex_lock(&g_mu);
        if (g_shown && now_s() - g_last_turn >= g_stale_s) {
            hud_out_clear();
            g_shown = false;
            say("no turn for %d s: HUD cleared", g_stale_s);
        }
        pthread_mutex_unlock(&g_mu);
    }
    return nullptr;
}

void on_turn(NaviNextTurnInfo *info)
{
    if (info) {
        pthread_mutex_lock(&g_mu);
        if (hud_ready()) {
            g_turn_seen = true;
            const long before = hud_out_frames();
            hud_out_carlife(info->action, info->next_turn, info->road, info->remain);
            if (hud_out_frames() != before)
                say("turn action=%d code=%d remain=%d", info->action, info->next_turn, info->remain);
            g_shown = info->action != hud_carlife::kActionEnd;
            g_last_turn = now_s();
            if (g_shown && !g_watch_started) {
                pthread_t t;
                if (pthread_create(&t, nullptr, watch, nullptr) == 0) {
                    pthread_detach(t);
                    g_watch_started = true;
                }
            }
        }
        pthread_mutex_unlock(&g_mu);
    }
    if (g_stock_turn) g_stock_turn(info);
}

void on_exception(void *e)
{
    pthread_mutex_lock(&g_mu);
    if (g_hud_ok && g_shown) {
        hud_out_clear();
        g_shown = false;
        say("CarLife connection exception: HUD cleared");
    }
    pthread_mutex_unlock(&g_mu);
    if (g_stock_exc) g_stock_exc(e);
}

}  // namespace

// The interposed CarLife library entries. Each keeps the stock handler and
// registers the wrapper in its place. RTLD_NEXT finds the real entry in
// libcarlifevehicle.so, which carlifeservice always links.
extern "C" __attribute__((visibility("default")))
int _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterNaviNextTurnInfoEPFvPN11CommonUtilH16NaviNextTurnInfoEE(void *self, TurnCb cb)
{
    RegTurnFn real = (RegTurnFn)dlsym(RTLD_NEXT, kRegTurn);
    if (!real) return 0;
    g_stock_turn = cb;
    say("CarLife next-turn handler wrapped (stock %p)", (void *)cb);
    return real(self, on_turn);
}

extern "C" __attribute__((visibility("default")))
int _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterConnectExceptionEPFvPN11CommonUtilH16ConnectExceptionEE(void *self, ExcCb cb)
{
    RegExcFn real = (RegExcFn)dlsym(RTLD_NEXT, kRegExc);
    if (!real) return 0;
    g_stock_exc = cb;
    return real(self, on_exception);
}
