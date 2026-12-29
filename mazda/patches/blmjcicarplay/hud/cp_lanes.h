// SPDX-License-Identifier: AGPL-3.0-or-later
//
// [AU] CarPlay lane guidance, stage 2: the HUD side.
//
// The iAP2 hook in ipoddev_full_auth (mazda/patches/ipoddev_full_auth,
// lane_format) writes the lanes the iPhone wants shown now to a one-line file:
//   cplanes v1 t=<epoch> state=<s> show=<0|1> idx=<k> n=<N> L=p/h/r,p/h/r,... [R=<road>]
// [AU 0.3.11] R= (last, optional) is the road the car is on now (cp_street.h).
// p / h = direction bits of the lane's arrows / the highlighted direction
// (same values as blmjciaapa/hud/hud_lane.h OD_*), r = 1 for a recommended
// lane. Lanes are left to right, like the HUD's 8 slots.
//
// This header parses that line and builds the 8 glyph bytes for
// VBS_NAVI_SetRecommLaneReq with the Android Auto patch's lane-code mapping
// and svcjcinavi's extended glyph table B (rendered on this car's HUD in the
// phase-0 lane test, 2026-11-12). Header-only and pure: host-tested in
// test/cp_lanes_test.cpp.

#ifndef LIBPATCH_BLMJCICARPLAY_CP_LANES_H
#define LIBPATCH_BLMJCICARPLAY_CP_LANES_H

#include "blmjciaapa/hud/hud_lane.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace cphud {

constexpr uint8_t kLaneHidden = 0xFF;      // SetRecommLaneReq: hide this slot
constexpr int     kLaneSlots  = 8;
constexpr long    kLaneFreshSec = 6;       // the hook rewrites the file at least every 2 s

struct CpLanes {
    long t = 0;
    int  state = -1;        // iAP2 RouteGuidanceState (1 active, 2 arrived, 0 none, ...)
    int  show = 0;
    int  n = 0;
    uint8_t present[kLaneSlots] = {};
    uint8_t highlight[kLaneSlots] = {};
    uint8_t rec[kLaneSlots] = {};
    char road[128] = {};    // current road (UTF-8 as sent), "" = not sent
};

// Parse one hand-off line. false if it is not a v1 line.
inline bool cp_lanes_parse(const char *line, CpLanes *out)
{
    if (!line || !out || strncmp(line, "cplanes v1 ", 11) != 0) return false;
    CpLanes l;
    int idx = 0;
    if (sscanf(line + 11, "t=%ld state=%d show=%d idx=%d n=%d", &l.t, &l.state, &l.show,
               &idx, &l.n) != 5) return false;
    if (l.n < 0) l.n = 0;
    if (l.n > kLaneSlots) l.n = kLaneSlots;
    const char *p = strstr(line, " L=");
    if (p) p += 3;
    // The lane list has no spaces, so the first " R=" after " L=" is the road field.
    if (const char *r = strstr(p ? p : line, " R=")) {
        r += 3;
        size_t n = strcspn(r, "\r\n");
        if (n > sizeof(l.road) - 1) {
            n = sizeof(l.road) - 1;
            while (n > 0 && (static_cast<unsigned char>(r[n]) & 0xC0) == 0x80) --n;
        }
        memcpy(l.road, r, n);
        l.road[n] = '\0';
    }
    for (int i = 0; i < l.n; ++i) {
        unsigned a = 0, b = 0, c = 0;
        if (!p || sscanf(p, "%u/%u/%u", &a, &b, &c) != 3) { l.n = i; break; }
        l.present[i] = static_cast<uint8_t>(a);
        l.highlight[i] = static_cast<uint8_t>(b);
        l.rec[i] = c ? 1 : 0;
        p = strchr(p, ',');
        if (p) ++p;
    }
    if (l.n == 0) l.show = 0;
    *out = l;
    return true;
}

// One lane (direction bits) -> OEM lane code 0..70, the same rules as
// oem_lane_code_for_aa() in hud_lane.h.
inline OemLaneCode cp_lane_code(unsigned present, unsigned hl, bool rec)
{
    if (!present) return OEM_LANE_NONE;
    OemLaneCode base = oem_base_code_for_dirs(present);
    const bool one_hl = hl && ((hl & (hl - 1)) == 0);
    if (rec && one_hl) {
        const OemLaneCode d = oem_detail_code(base, hl);
        if (d != OEM_LANE_NONE) return d;
    }
    if (base == OEM_LANE_NONE) {
        const unsigned pick = (rec && one_hl) ? hl : (present & (0u - present));
        base = oem_base_code_for_dirs(pick);
        if (base == OEM_LANE_NONE) base = OEM_LANE_STRAIGHT;
    }
    return rec ? base : static_cast<OemLaneCode>(base + OEM_LANE_NONREC_OFFSET);
}

// Lanes -> the 8 SetRecommLaneReq bytes (left to right, unused slots hidden).
inline void cp_lanes_wire(const CpLanes &l, uint8_t wire[kLaneSlots])
{
    for (int i = 0; i < kLaneSlots; ++i) wire[i] = kLaneHidden;
    if (!l.show) return;
    for (int i = 0; i < l.n && i < kLaneSlots; ++i) {
        const OemLaneCode c = cp_lane_code(l.present[i], l.highlight[i], l.rec[i] != 0);
        wire[i] = (c == OEM_LANE_NONE) ? kLaneHidden : oem_lane_glyph(c, OEM_LANE_TABLE_B);
    }
}

// Read the hand-off file. false (lanes hidden, state unknown) when it is
// missing, unreadable or older than kLaneFreshSec.
inline bool cp_lanes_read(const char *path, long now, CpLanes *out)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[512];
    const bool got = fgets(line, sizeof(line), f) != nullptr;
    fclose(f);
    if (!got || !cp_lanes_parse(line, out)) return false;
    if (now - out->t > kLaneFreshSec || out->t - now > kLaneFreshSec) return false;
    return true;
}

// ---- route end from the iAP2 route state ----------------------------------
// The HUD maneuver normally goes off on the OEM TurnByTurnEntity signal (entity != CARPLAY).
// On 2026-11-20 (au-0.3.7) Google Maps ended a route with state 0 and, 7 ms later, the empty
// "a nav app is here" update; jciCARPLAY then sent no entity signal at all and the HUD kept
// the last instruction until the next route. So the route state the iAP2 hook hands over
// decides too:
//   * Arrived (2) for kArrivedHoldSec -> maneuver off (an iPhone kept "Arrived" for 6 min).
//   * No route (0) for kNoRouteHoldSec -> maneuver off. Every route start or recalc passes
//     state 0 for a few ms only, so the hold keeps those from blinking the HUD.
// The hook writes the file only when the iPhone sends route messages; after a route end it
// goes quiet, so state 0 stays fresh for kLaneFreshSec (6 s): the hold must be shorter.
constexpr long kArrivedHoldSec = 5;
constexpr long kNoRouteHoldSec = 2;

enum RouteEndAction { ROUTE_KEEP = 0, ROUTE_OFF_ARRIVED, ROUTE_OFF_NO_ROUTE };

struct RouteEndWatch {
    int  state = -1;       // state being timed (0 or 2), -1 = none
    long since = 0;        // when it was first seen
    bool fired = false;    // already acted for this run of the state
};

// Call on every sender tick. fresh/state: cp_lanes_read(); live: a CarPlay maneuver is on
// the HUD (g_have_guidance). Returns the action to take now (at most once per run).
inline RouteEndAction route_end_update(RouteEndWatch *w, bool fresh, int state, bool live, long now)
{
    const int timed = (fresh && (state == 0 || state == 2)) ? state : -1;
    if (timed != w->state) { w->state = timed; w->since = now; w->fired = false; }
    if (timed < 0 || w->fired || !live) return ROUTE_KEEP;
    const long hold = timed == 2 ? kArrivedHoldSec : kNoRouteHoldSec;
    if (now - w->since < hold) return ROUTE_KEEP;
    w->fired = true;
    return timed == 2 ? ROUTE_OFF_ARRIVED : ROUTE_OFF_NO_ROUTE;
}

}  // namespace cphud

#endif
