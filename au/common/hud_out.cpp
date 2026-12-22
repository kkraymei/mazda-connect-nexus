// SPDX-License-Identifier: AGPL-3.0-or-later
// HUD output for CarLife and HiCar: see hud_out.h. The signal layout and
// the blanking frame are the Android Auto shim's (mazda/patches/blmjciaapa/hud/
// svcnavi_tx.cpp emit_guidance), so svcjcinavi cannot tell the two sources apart.
#include "hud_out.h"
#include "../hicar/petal.h"

#include "common/hud_carlife.h"
#include "common/hud_dist.h"
#include "common/hud_glyph.h"
#include "common/hud_text.h"
#include "common/oem/vbs_navi_hud.h"   // kAapSpeedSentinel

#include <dbus/dbus.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

const char *const kServiceBusFallback = "unix:path=/tmp/dbus_service_socket";
const char *const kPath   = "/com/NNG/Api/Server";
const char *const kIface  = "com.NNG.Api.Server.Guidance";
const char *const kMember = "GuidanceChangedForHUD";

struct Frame {
    uint32_t glyph;
    int32_t dist_x10;
    int32_t unit;
    char road[64];
};

DBusConnection *g_conn;
hud_out_log_fn g_log;
Frame g_last;
bool g_have_last, g_failed;
long g_frames;
int g_units = kHudUnitsMetric;

// The stick's region, exported by hicard.sh from hicar.conf: CPHUD_TRAFFIC=left|right
// (CarLife U-turns and roundabouts) and CPHUD_UNITS=metric|imperial|uk (bare metres
// from CarLife / HiCar). Unset: the build's default (AU: left, metric).
void apply_region()
{
    const char *t = getenv("CPHUD_TRAFFIC");
    if (t && !strcmp(t, "left")) hud_carlife::set_left_hand_traffic(true);
    else if (t && !strcmp(t, "right")) hud_carlife::set_left_hand_traffic(false);
    const char *u = getenv("CPHUD_UNITS");
    if (u && *u) g_units = hud_units_from_name(u);
}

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

bool append_i32(DBusMessageIter *it, int32_t v)
{
    return dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &v) != 0;
}

// GuidanceChangedForHUD: i i i s i i i i i i i i i i
//   dirIcon, maneuverDist (x10), distUnit, streetName, speedLimit, speedUnit, lane0..lane7
void emit(const Frame &f)
{
    if (!g_conn) return;
    if (g_have_last && memcmp(&f, &g_last, sizeof f) == 0) return;   // the HUD would not change
    DBusMessage *m = dbus_message_new_signal(kPath, kIface, kMember);
    if (!m) return;
    DBusMessageIter it;
    dbus_message_iter_init_append(m, &it);
    const char *s = f.road;
    bool ok = append_i32(&it, (int32_t)f.glyph) && append_i32(&it, f.dist_x10) && append_i32(&it, f.unit) &&
              dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &s) &&
              append_i32(&it, kAapSpeedSentinel) && append_i32(&it, 0);
    for (int i = 0; ok && i < 8; i++) ok = append_i32(&it, 0);           // no lanes from CarLife
    if (ok && dbus_connection_send(g_conn, m, nullptr)) {
        dbus_connection_flush(g_conn);
        g_last = f;
        g_have_last = true;
        g_frames++;
        say("HUD glyph=%u dist=%d unit=%d street=\"%s\"", f.glyph, f.dist_x10, f.unit, f.road);
    } else {
        say("HUD could not send GuidanceChangedForHUD");
    }
    dbus_message_unref(m);
}

}  // namespace

extern "C" int hud_out_open(const char *bus, hud_out_log_fn log)
{
    g_log = log;
    if (g_conn) return 0;
    apply_region();
    if (g_failed) return -1;
    if (!bus || !*bus) bus = getenv("JCI_SERVICE_BUS");
    if (!bus || !*bus) bus = kServiceBusFallback;
    DBusError e;
    dbus_error_init(&e);
    g_conn = dbus_connection_open_private(bus, &e);
    if (g_conn) {
        dbus_connection_set_exit_on_disconnect(g_conn, FALSE);
        if (!dbus_bus_register(g_conn, &e)) {
            dbus_connection_close(g_conn);
            dbus_connection_unref(g_conn);
            g_conn = nullptr;
        }
    }
    if (!g_conn) {
        say("HUD unavailable: %s (%s)", bus, dbus_error_is_set(&e) ? e.message : "no connection");
        dbus_error_free(&e);
        g_failed = true;
        return -1;
    }
    dbus_error_free(&e);
    g_have_last = false;
    say("HUD output on %s (GuidanceChangedForHUD, as Android Auto; %s-hand traffic, %s)", bus,
        hud_carlife::left_hand_traffic() ? "left" : "right",
        g_units == kHudUnitsImperial ? "ft/mi" : g_units == kHudUnitsUk ? "yd/mi" : "m/km");
    return 0;
}

static void guidance(uint32_t glyph, const char *road, int32_t meters)
{
    Frame f;
    memset(&f, 0, sizeof f);
    f.glyph = glyph;
    uint8_t unit = 0;
    meters_to_hud_units(meters, g_units, &f.dist_x10, &unit);
    f.unit = unit;
    if (hud_text::au_road_label(road ? road : "", f.road, sizeof f.road) == 0) { f.road[0] = ' '; f.road[1] = 0; }
    emit(f);
}

extern "C" void hud_out_carlife(int32_t action, int32_t code, const char *road, int32_t meters)
{
    if (action == hud_carlife::kActionEnd) { hud_out_clear(); return; }
    guidance(hud_carlife::turn_icon(code), road, meters);
}

extern "C" void hud_out_hicar(int glyph, const char *road, int32_t meters)
{
#define CHECK_ICON(name) static_assert(int(PETAL_##name) == int(HUD_##name), "HiCar glyph mismatch")
    CHECK_ICON(STRAIGHT);
    CHECK_ICON(LEFT); CHECK_ICON(RIGHT);
    CHECK_ICON(SLIGHT_LEFT); CHECK_ICON(SLIGHT_RIGHT);
    CHECK_ICON(SHARP_LEFT); CHECK_ICON(SHARP_RIGHT);
    CHECK_ICON(U_TURN_LEFT); CHECK_ICON(U_TURN_RIGHT);
#undef CHECK_ICON
    guidance(glyph, road, meters);
}

extern "C" void hud_out_clear(void)
{
    Frame f;
    memset(&f, 0, sizeof f);   // glyph 0, no distance, empty street: the AA shim's blanking frame
    emit(f);
}

extern "C" void hud_out_close(void)
{
    if (!g_conn) return;
    hud_out_clear();
    dbus_connection_close(g_conn);
    dbus_connection_unref(g_conn);
    g_conn = nullptr;
    g_have_last = false;
}

extern "C" long hud_out_frames(void) { return g_frames; }
