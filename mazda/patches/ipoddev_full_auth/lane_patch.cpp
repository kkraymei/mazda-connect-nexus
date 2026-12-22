// SPDX-License-Identifier: AGPL-3.0-or-later
// [AU] See lane_patch.h.

#include "lane_patch.h"

#include <stdio.h>
#include <string.h>

namespace {

constexpr size_t kLinkHeader = 9;
constexpr size_t kMsgHeader = 6;
constexpr uint16_t kIdentInfo = 0x1D01;
constexpr uint16_t kParamMsgsFromDevice = 7;
constexpr uint16_t kParamRouteGuidanceComponent = 30;
constexpr uint16_t kRgMaxLaneDescLen = 7;
constexpr uint16_t kRgMaxLaneStorage = 8;
constexpr uint16_t kLaneDescLen = 64;
constexpr uint16_t kLaneStorage = 8;

uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
void put16(uint8_t *p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }

uint8_t neg_sum(const uint8_t *p, size_t n)
{
    unsigned s = 0;
    for (size_t i = 0; i < n; ++i) s += p[i];
    return static_cast<uint8_t>((0x100u - (s & 0xFFu)) & 0xFFu);
}

// Walk TLVs in [p, p+n): calls f(id, data, data_len); false on malformed.
template <typename F>
bool walk(const uint8_t *p, size_t n, F f)
{
    size_t c = 0;
    while (c < n) {
        if (c + 4 > n) return false;
        const uint16_t l = be16(p + c);
        if (l < 4 || c + l > n) return false;
        if (!f(be16(p + c + 2), p + c + 4, static_cast<size_t>(l - 4))) return false;
        c += l;
    }
    return true;
}

struct Out {
    uint8_t *p; size_t cap; size_t n; bool ok;
    void bytes(const void *src, size_t len) {
        if (!ok || n + len > cap) { ok = false; return; }
        memcpy(p + n, src, len); n += len;
    }
    void u16(uint16_t v) { uint8_t b[2]; put16(b, v); bytes(b, 2); }
    void tlv_head(uint16_t total, uint16_t id) { u16(total); u16(id); }
};

}  // namespace

extern "C" size_t lane_patch_identify(const uint8_t *pkt, size_t len,
                                      uint8_t *out, size_t cap)
{
    if (!pkt || !out || len < kLinkHeader + kMsgHeader + 1) return 0;
    if (pkt[0] != 0xFF || pkt[1] != 0x5A) return 0;
    if (be16(pkt + 2) != len) return 0;
    if (pkt[4] & 0x80) return 0;                          // SYN: not a data packet
    if (neg_sum(pkt, 8) != pkt[8]) return 0;              // header checksum
    const uint8_t *pay = pkt + kLinkHeader;
    const size_t pay_len = len - kLinkHeader - 1;         // without payload checksum
    if (neg_sum(pay, pay_len) != pkt[len - 1]) return 0;  // payload checksum
    if (pay[0] != 0x40 || pay[1] != 0x40) return 0;
    if (be16(pay + 2) != pay_len || be16(pay + 4) != kIdentInfo) return 0;

    // Pass 1: is anything missing?
    bool need_msg = false, have_msgs_param = false, need_rg = false;
    bool ok = walk(pay + kMsgHeader, pay_len - kMsgHeader,
                   [&](uint16_t id, const uint8_t *d, size_t dl) -> bool {
        if (id == kParamMsgsFromDevice) {
            have_msgs_param = true;
            if (dl % 2) return false;
            bool has = false;
            for (size_t i = 0; i < dl; i += 2) if (be16(d + i) == LANE_MSG_LANE_GUIDANCE_INFO) has = true;
            if (!has) need_msg = true;
        } else if (id == kParamRouteGuidanceComponent) {
            bool has7 = false, has8 = false;
            if (!walk(d, dl, [&](uint16_t sid, const uint8_t *, size_t) -> bool {
                    if (sid == kRgMaxLaneDescLen) has7 = true;
                    if (sid == kRgMaxLaneStorage) has8 = true;
                    return true; })) return false;
            if (!has7 || !has8) need_rg = true;
        }
        return true;
    });
    if (!ok || !have_msgs_param || (!need_msg && !need_rg)) return 0;

    // Pass 2: rebuild.
    Out o{out, cap, 0, true};
    o.bytes(pkt, kLinkHeader);                 // header, fixed up below
    o.bytes(pay, kMsgHeader);                  // 40 40 len id, len fixed below
    ok = walk(pay + kMsgHeader, pay_len - kMsgHeader,
              [&](uint16_t id, const uint8_t *d, size_t dl) -> bool {
        if (id == kParamMsgsFromDevice && need_msg) {
            o.tlv_head(static_cast<uint16_t>(dl + 6), id);
            o.bytes(d, dl);
            o.u16(LANE_MSG_LANE_GUIDANCE_INFO);
        } else if (id == kParamRouteGuidanceComponent) {
            bool has7 = false, has8 = false;
            walk(d, dl, [&](uint16_t sid, const uint8_t *, size_t) -> bool {
                if (sid == kRgMaxLaneDescLen) has7 = true;
                if (sid == kRgMaxLaneStorage) has8 = true;
                return true; });
            const size_t extra = (has7 ? 0 : 6) + (has8 ? 0 : 6);
            if (dl + 4 + extra > 0xFFFF) return false;
            o.tlv_head(static_cast<uint16_t>(dl + 4 + extra), id);
            o.bytes(d, dl);
            if (!has7) { o.tlv_head(6, kRgMaxLaneDescLen); o.u16(kLaneDescLen); }
            if (!has8) { o.tlv_head(6, kRgMaxLaneStorage); o.u16(kLaneStorage); }
        } else {
            o.tlv_head(static_cast<uint16_t>(dl + 4), id);
            o.bytes(d, dl);
        }
        return o.ok;
    });
    if (!ok || !o.ok) return 0;
    const size_t new_pay = o.n - kLinkHeader;
    const size_t new_len = o.n + 1;
    if (new_pay > 0xFFFF || new_len > 0xFFFF || new_len > cap) return 0;
    put16(out + kLinkHeader + 2, static_cast<uint16_t>(new_pay));
    put16(out + 2, static_cast<uint16_t>(new_len));
    out[8] = neg_sum(out, 8);
    out[o.n] = neg_sum(out + kLinkHeader, new_pay);
    return new_len;
}

extern "C" int lane_decode(const uint8_t *msg, size_t len, char *out,
                           size_t out_size)
{
    if (!msg || !out || out_size == 0) return -1;
    out[0] = '\0';
    if (len < kMsgHeader || msg[0] != 0x40 || msg[1] != 0x40) return -1;
    size_t pos = 0;
    int lanes = 0;
    auto add = [&](const char *fmt, unsigned long long a, unsigned long long b) {
        if (pos >= out_size) return;
        int n = snprintf(out + pos, out_size - pos, fmt, a, b);
        if (n > 0) pos += static_cast<size_t>(n);
        if (pos >= out_size) pos = out_size - 1;
    };
    auto num = [](const uint8_t *d, size_t dl, unsigned long long *v) -> bool {
        if (dl != 1 && dl != 2 && dl != 4 && dl != 8) return false;
        unsigned long long x = 0;
        for (size_t i = 0; i < dl; ++i) x = (x << 8) | d[i];
        *v = x;
        return true;
    };
    bool ok = walk(msg + kMsgHeader, len - kMsgHeader,
                   [&](uint16_t id, const uint8_t *d, size_t dl) -> bool {
        unsigned long long v = 0;
        if (id == 2) {                         // LaneInformation (group, one per lane)
            add(" [lane%llu", static_cast<unsigned long long>(lanes), 0);
            ++lanes;
            return walk(d, dl, [&](uint16_t sid, const uint8_t *sd, size_t sdl) -> bool {
                unsigned long long sv = 0;
                if (num(sd, sdl, &sv)) add(" %llu=%llu", sid, sv);
                else add(" %llu:len%llu", sid, sdl);
                return true;
            }) && (add("]", 0, 0), true);
        }
        if (num(d, dl, &v)) add(" %llu=%llu", id, v);
        else add(" %llu:len%llu", id, dl);
        return true;
    });
    return ok ? lanes : -1;
}

// ===== [AU] stage 2 =========================================================

extern "C" unsigned lane_dir_from_angle(int a)
{
    a %= 360;
    if (a > 180) a -= 360;
    if (a <= -180) a += 360;
    const int m = a < 0 ? -a : a;
    if (m <= 22) return LANE_DIR_STRAIGHT;
    if (a > 0) return m <= 67 ? LANE_DIR_SLIGHT_R : m <= 112 ? LANE_DIR_RIGHT : LANE_DIR_SHARP_R;
    return m <= 67 ? LANE_DIR_SLIGHT_L : m <= 112 ? LANE_DIR_LEFT : LANE_DIR_SHARP_L;
}

extern "C" int lane_parse(const uint8_t *msg, size_t len, lane_set *out)
{
    if (!msg || !out || len < kMsgHeader || msg[0] != 0x40 || msg[1] != 0x40) return -1;
    if (be16(msg + 4) != LANE_MSG_LANE_GUIDANCE_INFO) return -1;
    memset(out, 0, sizeof(*out));
    out->index = -1;
    bool ok = walk(msg + kMsgHeader, len - kMsgHeader,
                   [&](uint16_t id, const uint8_t *d, size_t dl) -> bool {
        if (id == 1 && dl == 2) out->index = be16(d);
        if (id != 2) return true;
        int pos = -1, status = 0;
        unsigned present = 0, hl = 0;
        if (!walk(d, dl, [&](uint16_t sid, const uint8_t *sd, size_t sdl) -> bool {
                if (sid == 0 && sdl == 2) pos = be16(sd);
                else if (sid == 1 && sdl == 1) status = sd[0];
                else if (sid == 2 && sdl == 2) present |= lane_dir_from_angle(static_cast<int16_t>(be16(sd)));
                else if (sid == 3 && sdl == 2) hl |= lane_dir_from_angle(static_cast<int16_t>(be16(sd)));
                return true; })) return false;
        if (pos < 0) pos = out->count;
        if (pos >= LANE_MAX) return true;           // HUD has 8 slots
        const bool rec = status >= 1 || hl != 0;
        if (rec && !hl) hl = present;               // recommended, no single direction
        present |= hl;                              // the highlight is an arrow of this lane
        if (!present) present = LANE_DIR_STRAIGHT;
        out->present[pos] = static_cast<uint8_t>(present);
        out->highlight[pos] = static_cast<uint8_t>(rec ? hl : 0);
        out->recommended[pos] = rec ? 1 : 0;
        if (pos + 1 > out->count) out->count = pos + 1;
        return true;
    });
    return ok ? out->count : -1;
}

extern "C" size_t lane_format(char *out, size_t out_size, long t, int state,
                              int show, const lane_set *set)
{
    if (!out || out_size == 0) return 0;
    const int n = (set && show) ? set->count : 0;
    int w = snprintf(out, out_size, "cplanes v1 t=%ld state=%d show=%d idx=%d n=%d L=",
                     t, state, n > 0 ? 1 : 0, set ? set->index : -1, n);
    if (w < 0) { out[0] = '\0'; return 0; }
    size_t pos = static_cast<size_t>(w) < out_size ? static_cast<size_t>(w) : out_size - 1;
    for (int i = 0; i < n && pos + 16 < out_size; ++i) {
        w = snprintf(out + pos, out_size - pos, "%s%u/%u/%u", i ? "," : "",
                     set->present[i], set->highlight[i], set->recommended[i]);
        if (w > 0) pos += static_cast<size_t>(w);
    }
    if (pos + 2 <= out_size) { out[pos++] = '\n'; out[pos] = '\0'; }
    return pos;
}

extern "C" size_t lane_append_road(char *line, size_t line_size, const char *road)
{
    if (!line || line_size == 0) return 0;
    size_t pos = strnlen(line, line_size - 1);
    if (!road || !road[0]) return pos;
    while (pos > 0 && (line[pos - 1] == '\n' || line[pos - 1] == '\r')) line[--pos] = '\0';
    size_t n = strlen(road);
    if (n > LANE_ROAD_MAX) {
        n = LANE_ROAD_MAX;
        while (n > 0 && (static_cast<unsigned char>(road[n]) & 0xC0) == 0x80) --n;
    }
    if (pos + 3 + n + 2 > line_size) {           // no room: keep the line as it was
        line[pos++] = '\n';
        line[pos] = '\0';
        return pos;
    }
    memcpy(line + pos, " R=", 3);
    pos += 3;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(road[i]);
        line[pos++] = (c < 0x20 || c == 0x7F) ? ' ' : static_cast<char>(c);
    }
    line[pos++] = '\n';
    line[pos] = '\0';
    return pos;
}
