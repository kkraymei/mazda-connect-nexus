// SPDX-License-Identifier: AGPL-3.0-or-later
// One inbound iAP2 link on stdin. Never issue commands to the phone.
#include "ipoddev_full_auth/iap2_parser.h"
#include "common/cp_turn.h"
#include "common/hud_glyph.h"
#include "../hud/g5_hud.h"
#include <errno.h>
#include <poll.h>
#include "../../au/common/hud_out.h"
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace {
iap2_parser parser;
struct Route {
    uint8_t glyph[65536]; // indexed by the full unsigned maneuver index
    uint16_t head;
    bool selected, distance;
    int32_t meters;
    time_t last;
} route;
bool shown;

time_t now()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

void paint()
{
    unsigned icon = route.selected && route.distance ? route.glyph[route.head] : 0;
    if (icon) g5_hud_show_glyph(icon, route.meters);
    else if (shown) g5_hud_clear();
    shown = icon != 0;
}

void reset()
{
    memset(&route, 0, sizeof route);
    paint();
}

uint16_t be16(const uint8_t *p) { return uint16_t(p[0] * 256 + p[1]); }

void receive(void *, const iap2_event *e)
{
    if (!e->link.header_checksum_ok || !e->link.payload_checksum_ok) return;
    if (e->kind == IAP2_EVENT_LINK_PACKET && (e->link.control & (IAP2_CTRL_RST | IAP2_CTRL_SYN)))
        reset();
    if (e->kind != IAP2_EVENT_CONTROL_MESSAGE) return;
    if (e->message_id == 0x5203) { reset(); return; }
    const bool plan = e->message_id == 0x5202;
    if (!plan && e->message_id != 0x5201) return;

    // Validate the entire TLV list before changing any display state.
    int index = -1, type = -1, side = 0, junction = 0, angle = 0;
    int head = -1, state = -1;
    int32_t meters = -1;
    size_t cursor = 0;
    iap2_tlv t;
    int rc;
    while ((rc = iap2_tlv_next(e->message, e->message_size, &cursor, &t)) > 0) {
        const uint8_t *p = t.data;
        size_t n = t.data_length;
        if (plan) {
            switch (t.id) {
            case 1: if (n != 2) return; index = be16(p); break;
            case 3: if (n != 1) return; type = *p; break;
            case 8: if (n != 1) return; side = *p; break;
            case 9: if (n != 1) return; junction = *p; break;
            case 11: if (n != 2) return; angle = int16_t(be16(p)); break;
            }
        } else if (t.id == 1) {
            if (n != 1) return;
            state = *p;
        } else if (t.id == 10) {
            if (n != 4 || (*p & 128)) return;
            meters = int32_t(be16(p)) * 65536 + be16(p + 2);
        } else if (t.id == 13) {
            if (n % 2) return;
            head = n ? be16(p) : -2;
        }
    }
    if (rc < 0) return;
    if (plan) {
        if (index < 0 || type < 0) return;
        if (index == 0) reset();
        const auto m = cp_turn::classify(type, junction, angle, side);
        route.glyph[index] = type > 53 || cp_turn::is_context_type(type) ? 0 :
            turn_icon(m.event, m.side, m.angle, roundabout_icon_iap2);
    } else {
        if (state == 0 || state == 2 || head == -2) { reset(); return; }
        if (head < 0 && meters < 0) return;
        if (head >= 0) {
            if (!route.selected || route.head != head) route.distance = false;
            route.head = uint16_t(head);
            route.selected = true;
        }
        if (meters >= 0 && route.selected) {
            route.distance = true;
            route.meters = meters;
        }
        route.last = now();
    }
    paint();
}
}

int main()
{
    iap2_parser_init(&parser);
    if (hud_out_open(nullptr, nullptr)) return 1;
    pollfd fd{STDIN_FILENO, POLLIN, 0};
    int result = 0;
    for (;;) {
        int ready = poll(&fd, 1, 1000);
        if (route.selected && now() - route.last >= 30) reset();
        if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
        if (ready < 0) { result = 1; break; }
        uint8_t buf[8192];
        ssize_t n = read(fd.fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result = n < 0; break; }
        iap2_parser_feed(&parser, IAP2_DIRECTION_INBOUND, IAP2_TRANSPORT_LIBC_READ_WRITE,
                         buf, size_t(n), receive, nullptr);
    }
    g5_hud_close();
    return result;
}
