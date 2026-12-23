// SPDX-License-Identifier: AGPL-3.0-or-later
//
// External speed limit for the HUD: the value the C3 (MdPilot, the fused
// camera / OSM / head-unit-map limit) sends to the instrument cluster, sent
// to the head unit over UDP so the HUD shows the same number as the cluster.
//
// The cluster reads the C3's CAN 0x35F; the head unit cannot see that frame,
// so the C3 also sends the value here. Protocol (MdPilot docs/tsr/hud-sync.md):
//
//   C3 -> CMU  UDP :46100, one ASCII line, <= 128 bytes, every 0.2 s
//              "MAPILOT1 seq=<u32> code=<limit km/h> cam=<0|1> src=<word>\n"
//   CMU -> C3  to the packet's source address/port, one reply per valid packet
//              "MAPILOT1 ack=<seq> oem=<km/h> override=<0|1> oem_age_ms=<ms|-1>\n"
//
// Rules on this side:
//   * a packet with another header, a missing or repeated key, or a code
//     outside kCodes is dropped whole; unknown extra keys are ignored;
//   * only senders on the wired C3 link (common/usb_link.h, 192.168.55.0/24,
//     arriving on that interface) or the head unit's Wi-Fi network
//     (192.168.53.0/24);
//   * freshness is our own monotonic receive time, never the C3's clock:
//     no valid packet for kFreshMs -> no override;
//   * code 0, stale or invalid -> the HUD shows the stock navigation limit,
//     exactly as without this feature. Every failure falls back to stock.
//   * seq: a packet that is not newer than the last accepted one (serial
//     number arithmetic) is a duplicate or reordered and is ignored, unless
//     the link went stale (a restarted C3 starts its seq again).
//
// Header-only and logging-free (pure logic + formatting) so the host test
// (test/ext_speed_test.cpp) exercises exactly the code the shim runs.

#ifndef LIBPATCH_COMMON_EXT_SPEED_H
#define LIBPATCH_COMMON_EXT_SPEED_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace ext_speed {

constexpr uint16_t kPort       = 46100;
constexpr size_t   kMaxPacket  = 128;
constexpr int64_t  kFreshMs    = 1500;
// Head unit Wi-Fi network (host byte order): 192.168.53.0/24.
constexpr uint32_t kNet        = (192u << 24) | (168u << 16) | (53u << 8);
constexpr uint32_t kNetMask    = 0xFFFFFF00u;
// com.jci.vbs.navi speed unit for km/h (the CarPlay shim's [EU FIX]:
// 1 = mph mis-renders a 50 km/h sign; 2 = km/h).
constexpr uint8_t  kUnitKmh    = 2;
constexpr uint8_t  kUnitMph    = 1;

inline bool allowed_code(unsigned long c)
{
    static const uint16_t kCodes[] = { 0, 5, 10, 15, 20, 25, 30, 40, 50, 60,
                                       70, 80, 90, 100, 110, 120 };
    for (size_t i = 0; i < sizeof(kCodes) / sizeof(kCodes[0]); ++i)
        if (kCodes[i] == c) return true;
    return false;
}

inline bool from_hotspot(uint32_t addr_host_order)
{
    return (addr_host_order & kNetMask) == kNet;
}

struct Packet {
    uint32_t seq;
    uint16_t code;
    uint8_t  cam;
    char     src[8];
};

// Strict unsigned decimal of [p, end): digits only, no sign, <= max.
inline bool parse_num(const char *p, const char *end, unsigned long max,
                      unsigned long *out)
{
    if (p == end || end - p > 10) return false;
    unsigned long v = 0;
    for (; p < end; ++p) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + static_cast<unsigned long>(*p - '0');
        if (v > max) return false;
    }
    *out = v;
    return true;
}

inline bool parse(const char *buf, size_t n, Packet *out)
{
    if (buf == nullptr || n == 0 || n > kMaxPacket) return false;
    // Strip one trailing "\n" (or "\r\n"); any other control byte rejects.
    if (buf[n - 1] == '\n') --n;
    if (n > 0 && buf[n - 1] == '\r') --n;
    for (size_t i = 0; i < n; ++i)
        if (buf[i] < 0x20 || buf[i] > 0x7E) return false;

    const char *p = buf, *end = buf + n;
    Packet pk = {};
    bool have_seq = false, have_code = false, have_cam = false, have_src = false;
    bool first = true;
    while (p < end) {
        while (p < end && *p == ' ') ++p;
        if (p == end) break;
        const char *tok = p;
        while (p < end && *p != ' ') ++p;
        const char *tend = p;
        if (first) {
            if (tend - tok != 8 || memcmp(tok, "MAPILOT1", 8) != 0) return false;
            first = false;
            continue;
        }
        const char *eq = static_cast<const char *>(memchr(tok, '=', static_cast<size_t>(tend - tok)));
        if (eq == nullptr || eq == tok) return false;
        const size_t klen = static_cast<size_t>(eq - tok);
        const char *v = eq + 1;
        unsigned long num = 0;
        if (klen == 3 && memcmp(tok, "seq", 3) == 0) {
            if (have_seq || !parse_num(v, tend, 0xFFFFFFFFul, &num)) return false;
            pk.seq = static_cast<uint32_t>(num); have_seq = true;
        } else if (klen == 4 && memcmp(tok, "code", 4) == 0) {
            if (have_code || !parse_num(v, tend, 999, &num) || !allowed_code(num)) return false;
            pk.code = static_cast<uint16_t>(num); have_code = true;
        } else if (klen == 3 && memcmp(tok, "cam", 3) == 0) {
            if (have_cam || !parse_num(v, tend, 1, &num)) return false;
            pk.cam = static_cast<uint8_t>(num); have_cam = true;
        } else if (klen == 3 && memcmp(tok, "src", 3) == 0) {
            const size_t vlen = static_cast<size_t>(tend - v);
            if (have_src || vlen == 0 || vlen >= sizeof(pk.src)) return false;
            for (const char *c = v; c < tend; ++c)
                if (*c < 'a' || *c > 'z') return false;
            memcpy(pk.src, v, vlen);
            pk.src[vlen] = '\0';
            have_src = true;
        }
        // other keys: ignored (forward compatible)
    }
    if (first || !have_seq || !have_code || !have_cam || !have_src) return false;
    *out = pk;
    return true;
}

// The stock navigation's HUD limit as km/h for the reply (0 = none).
// 0 and 0xFFFF are the HUD's "no limit" values; unit 1 is mph.
inline uint16_t oem_kmh(uint16_t limit, uint8_t unit)
{
    if (limit == 0 || limit == 0xFFFF) return 0;
    if (unit == kUnitMph) return static_cast<uint16_t>((limit * 1609u + 500u) / 1000u);
    return limit;
}

// Last accepted packet. Not thread-safe by itself: the shim guards it.
struct Tracker {
    bool     have  = false;
    uint32_t seq   = 0;
    uint16_t code  = 0;
    uint8_t  cam   = 0;
    int64_t  rx_ms = 0;

    bool fresh(int64_t now_ms) const
    {
        return have && now_ms - rx_ms >= 0 && now_ms - rx_ms <= kFreshMs;
    }

    // True if the packet was taken (newer than the last one, or the link
    // had gone stale). A replay or reordered packet changes nothing.
    bool accept(const Packet &pk, int64_t now_ms)
    {
        if (fresh(now_ms) && static_cast<int32_t>(pk.seq - seq) <= 0) return false;
        have = true; seq = pk.seq; code = pk.code; cam = pk.cam; rx_ms = now_ms;
        return true;
    }

    // The limit to paint (km/h), or 0 = leave the stock value.
    uint16_t override_code(int64_t now_ms) const
    {
        return fresh(now_ms) ? code : 0;
    }
};

inline int format_ack(char *out, size_t cap, uint32_t seq, uint16_t oem,
                      bool override_on, long oem_age_ms)
{
    return snprintf(out, cap, "MAPILOT1 ack=%lu oem=%u override=%d oem_age_ms=%ld\n",
                    static_cast<unsigned long>(seq), static_cast<unsigned>(oem),
                    override_on ? 1 : 0, oem_age_ms < 0 ? -1L : oem_age_ms);
}

inline int64_t now_ms()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

} // namespace ext_speed

#endif // LIBPATCH_COMMON_EXT_SPEED_H
