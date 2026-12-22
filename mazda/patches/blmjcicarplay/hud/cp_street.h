// SPDX-License-Identifier: AGPL-3.0-or-later
//
// [AU 0.3.11] CarPlay street strip: the road you are on, on long legs.
//
// The HUD shows the street strip for a few seconds after each sync_bit change and then hides
// it by itself (drive 070: one "nav street" per 1.3-1.6 km leg, the name visible for about
// 100-200 m after the turn). The strip text is the NEXT maneuver's road ("To Wattle St").
// The iPhone also sends the road the car is on now (iAP2 RouteGuidanceUpdate 0x5201 param 3,
// CurrentRoadName; Google Maps fills it in ~85% of the updates, Amap never). The iAP2 hook
// passes it on in the lane hand-off file (" R=<road>", see lane_patch.h lane_append_road).
//
// Rules (user decision 2026-12-02), evaluated on every HUD push while a maneuver is shown:
//   * a new maneuver pages "To <next road>" as before;
//   * after_s seconds after the turn, if the next maneuver is still more than far_m away and the
//     current road is usable, switch the strip to the current road (no "To ") and page once;
//   * the current road changes on the way: page the new name (at most every kMinGapSec);
//   * within near_m of the next maneuver: back to "To <next road>", page once;
//   * repeat_s > 0: re-page whatever the strip shows (current road or "To <next road>") when
//     nothing paged it for repeat_s seconds, so it stays up. [AU 0.3.12] On the car (0.3.11,
//     2026-12-02) every page brought the strip back and it hid again after a few seconds; the
//     user wants it to stay, so the default is 6 s (the 0.3.4 value). A re-page may blink.
// The current road is unusable when the hand-off file is stale, the text has no ASCII letter
// or digit after the HUD-font filter (Chinese only), or it is "Unnamed Road".
//
// Settings: libpatch.conf key cp_street_current = <far_m> <near_m> <after_s> [<repeat_s>],
// or 0 / off to keep the old behaviour. Header-only and pure: test/cp_street_test.cpp.

#ifndef LIBPATCH_BLMJCICARPLAY_CP_STREET_H
#define LIBPATCH_BLMJCICARPLAY_CP_STREET_H

#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace cphud {

constexpr long kMinGapSec = 5;   // shortest time between a page and a switch to / rename of the current road

struct StreetCfg {
    bool on = true;
    long far_m = 1000;
    long near_m = 500;
    long after_s = 12;
    long repeat_s = 6;
};

// Value of cp_street_current. Anything malformed keeps the defaults.
inline StreetCfg street_cfg_parse(const char *val)
{
    StreetCfg c;
    if (!val) return c;
    while (*val == ' ' || *val == '\t') ++val;
    if (strncasecmp(val, "off", 3) == 0 || strncasecmp(val, "false", 5) == 0) { c.on = false; return c; }
    long a = -1, b = -1, d = -1, r = 0;
    const int n = sscanf(val, "%ld %ld %ld %ld", &a, &b, &d, &r);
    if (n == 1 && a == 0) { c.on = false; return c; }
    if (n < 3 || a <= 0 || b < 0 || b >= a || a > 100000 || d < 0 || d > 600 || r < 0 || r > 600)
        return c;
    c.far_m = a; c.near_m = b; c.after_s = d; c.repeat_s = (n >= 4) ? r : 0;
    return c;
}

// cp_street_current from a libpatch.conf text (one key = value per line, '#' comments).
// false when the key is not there.
inline bool street_cfg_from_conf(const char *text, StreetCfg *out)
{
    static const char kKey[] = "cp_street_current";
    const char *p = text;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        const size_t len = eol ? static_cast<size_t>(eol - p) : strlen(p);
        char line[160];
        const size_t n = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
        memcpy(line, p, n); line[n] = '\0';
        char *s = line;
        while (*s == ' ' || *s == '\t') ++s;
        if (strncasecmp(s, kKey, sizeof(kKey) - 1) == 0) {
            char *q = s + sizeof(kKey) - 1;
            while (*q == ' ' || *q == '\t') ++q;
            if (*q == '=') {
                ++q;
                if (char *hash = strchr(q, '#')) *hash = '\0';
                *out = street_cfg_parse(q);
                return true;
            }
        }
        p = eol ? eol + 1 : nullptr;
    }
    return false;
}

inline bool street_usable(const char *road)
{
    if (!road || !road[0]) return false;
    if (strcmp(road, "Unnamed Road") == 0) return false;
    for (const char *s = road; *s; ++s)
        if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))
            return true;
    return false;
}

struct StreetPager {
    bool current = false;     // the strip shows the current road
    long paged_at = 0;        // last sync_bit change, any cause
    long turn_at = 0;         // last maneuver change (after_s counts from here)
    char shown[128] = {};     // current road on the strip (HUD-font filtered)
    long repeats = 0;         // repeat_s re-pages since the last other action (for the log)
};

enum StreetAct {
    STREET_KEEP = 0,
    STREET_TO_CURRENT,        // next -> current road (page)
    STREET_RENAMED,           // current road changed (page)
    STREET_REPEAT,            // repeat_s re-page of the strip as it is
    STREET_TO_NEXT,           // near the maneuver: back to "To <next>" (page)
    STREET_LOST,              // current road gone (stale / unusable): back to next, no page
};

// No maneuver on the HUD (blank frame, route over): forget everything.
inline void street_reset(StreetPager *p) { p->current = false; p->shown[0] = '\0'; }

// One HUD push with a maneuver shown.
//   turn_changed: the next maneuver changed (send_one pages it anyway)
//   paged:        send_one pages this push anyway (turn or lane change)
//   road:         current road after the HUD-font filter, "" / nullptr = none or stale
//   dist_m:       metres to the next maneuver, < 0 = unknown
// *bump = true when this push must page (change sync_bit) for the street strip.
inline StreetAct street_update(StreetPager *p, const StreetCfg &c, bool turn_changed, bool paged,
                               const char *road, long dist_m, long now, bool *bump)
{
    *bump = false;
    if (turn_changed) {
        p->current = false;
        p->shown[0] = '\0';
        p->paged_at = now;
        p->turn_at = now;
        return STREET_KEEP;
    }
    if (paged) p->paged_at = now;
    if (!c.on) return STREET_KEEP;

    const bool usable = street_usable(road);
    const bool known = dist_m >= 0;
    StreetAct act = STREET_KEEP;
    if (p->current) {
        if (known && dist_m <= c.near_m) {
            p->current = false;
            p->shown[0] = '\0';
            act = STREET_TO_NEXT;
        } else if (!usable) {
            p->current = false;
            p->shown[0] = '\0';
            return STREET_LOST;
        } else if (strcmp(p->shown, road) != 0) {
            if (now - p->paged_at < kMinGapSec) return STREET_KEEP;   // ask again next push
            snprintf(p->shown, sizeof(p->shown), "%s", road);
            act = STREET_RENAMED;
        } else if (c.repeat_s > 0 && now - p->paged_at >= c.repeat_s) {
            act = STREET_REPEAT;
        }
    } else if (usable && known && dist_m > c.far_m && now - p->turn_at >= c.after_s &&
               now - p->paged_at >= kMinGapSec) {
        p->current = true;
        snprintf(p->shown, sizeof(p->shown), "%s", road);
        act = STREET_TO_CURRENT;
    } else if (c.repeat_s > 0 && now - p->paged_at >= c.repeat_s) {
        act = STREET_REPEAT;      // "To <next road>" stays up too
    }
    if (act != STREET_KEEP) {
        *bump = true;
        p->paged_at = now;
    }
    return act;
}

inline const char *street_act_name(StreetAct a)
{
    switch (a) {
    case STREET_TO_CURRENT: return "current road";
    case STREET_RENAMED:    return "current road renamed";
    case STREET_REPEAT:     return "current road re-page";
    case STREET_TO_NEXT:    return "back to next maneuver";
    case STREET_LOST:       return "current road gone, back to next maneuver";
    default:                return "keep";
    }
}

}  // namespace cphud

#endif
