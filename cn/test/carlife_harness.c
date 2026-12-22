/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Plays carlifeservice for the CarLife hook test under qemu-arm.
 *
 * Built twice from this file:
 *   -DVEHICLE_LIB  -> libfakevehicle.so: stands in for libcarlifevehicle.so's
 *                     CCarLifeLib::cmdRegister* entries (stores the handler);
 *   (default)      -> carlife_harness: registers a "stock" handler the way
 *                     carlifeservice does, then feeds next-turn messages from
 *                     stdin ("<action> <code> <remain> [road]", or "exception",
 *                     or "sleep <ms>") through whatever handler ended up
 *                     registered, and checks the stock handler still got each
 *                     message unchanged.
 *
 * With libcphud-cn-carlife.so preloaded, the registered handler is the hook's
 * wrapper, so the HUD frames (from fake_remote) show what the car would get. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct NaviNextTurnInfo {
    int32_t action, next_turn;
    const char *road;
    int32_t total, remain, time;
};
typedef void (*TurnCb)(struct NaviNextTurnInfo *);
typedef void (*ExcCb)(void *);

#ifdef VEHICLE_LIB

TurnCb g_vehicle_turn;
ExcCb g_vehicle_exc;

int _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterNaviNextTurnInfoEPFvPN11CommonUtilH16NaviNextTurnInfoEE(void *self, TurnCb cb)
{
    (void)self;
    g_vehicle_turn = cb;
    return 0;
}

int _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterConnectExceptionEPFvPN11CommonUtilH16ConnectExceptionEE(void *self, ExcCb cb)
{
    (void)self;
    g_vehicle_exc = cb;
    return 0;
}

#else

extern TurnCb g_vehicle_turn;
extern ExcCb g_vehicle_exc;
int _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterNaviNextTurnInfoEPFvPN11CommonUtilH16NaviNextTurnInfoEE(void *, TurnCb);
int _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterConnectExceptionEPFvPN11CommonUtilH16ConnectExceptionEE(void *, ExcCb);

static struct NaviNextTurnInfo g_seen;
static int g_stock_calls, g_exc_calls;

static void stock_turn(struct NaviNextTurnInfo *i) { g_seen = *i; g_stock_calls++; }
static void stock_exc(void *e) { (void)e; g_exc_calls++; }

int main(void)
{
    static char self[64];
    _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterNaviNextTurnInfoEPFvPN11CommonUtilH16NaviNextTurnInfoEE(self, stock_turn);
    _ZN12CCarLifeLibH11CCarLifeLib27cmdRegisterConnectExceptionEPFvPN11CommonUtilH16ConnectExceptionEE(self, stock_exc);
    printf("handler %s\n", g_vehicle_turn == stock_turn ? "stock" : "wrapped");

    char line[256];
    int bad = 0, turns = 0;
    while (fgets(line, sizeof line, stdin)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char road[128] = "";
        int a, c, r, ms;
        if (sscanf(line, "sleep %d", &ms) == 1) { usleep((useconds_t)ms * 1000); continue; }
        if (strncmp(line, "exception", 9) == 0) { if (g_vehicle_exc) g_vehicle_exc(NULL); continue; }
        if (sscanf(line, "%d %d %d %127s", &a, &c, &r, road) < 3) continue;
        struct NaviNextTurnInfo i = {a, c, road, r * 3, r, r / 10};
        g_vehicle_turn(&i);
        turns++;
        if (g_stock_calls != turns || g_seen.action != a || g_seen.next_turn != c || g_seen.remain != r ||
            g_seen.road != i.road || g_seen.total != r * 3) {
            printf("stock handler did not get turn %d unchanged\n", turns);
            bad++;
        }
    }
    printf("turns %d, stock calls %d, exceptions passed on %d\n", turns, g_stock_calls, g_exc_calls);
    return bad ? 1 : 0;
}

#endif
