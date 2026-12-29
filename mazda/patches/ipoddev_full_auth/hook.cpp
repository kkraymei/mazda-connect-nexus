// SPDX-License-Identifier: AGPL-3.0-or-later
//
// iAP2 capture shim for /usr/bin/ipoddev_full_auth ([AU] plus the lane identify patch).
//
// The devicemanager service starts ipoddev_full_auth as a child. LD_PRELOAD is
// put on the devicemanager service so this library is inherited by that child;
// the constructor then gates every action on an exact argv[0] basename match.
//
// Hook points:
//   * libusb_bulk_transfer / libusb_interrupt_transfer: the actual iAP2 USB
//     carrier used by this firmware;
//   * read/write/send/recv: transport-independent fallback for builds or
//     wireless paths that use a device descriptor/socket directly.
//
// Neither path changes return values, buffers, or timing beyond passive
// post-call parsing - except [AU] the one outbound IdentificationInformation,
// which write() sends with lane guidance declared (lane_patch.h). Link packets are reassembled per direction, so a frame
// split over several USB transfers is still decoded once and complete.

#include "iap2_parser.h"
#include "lane_patch.h"

#include <dirent.h>
#include <errno.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define CAPTURE_EXPORT __attribute__((visibility("default")))

namespace {

constexpr size_t kLogLimit = 24u * 1024u * 1024u;
// [AU] /data_persist also holds the unit's settings; it must never fill up.
// Each ipoddev start is a new session with five new files, so cap both the
// session (all five files together) and the whole log folder.
constexpr unsigned long kSessionBudget = 16ul * 1024ul * 1024ul;
constexpr unsigned long long kDirBudget = 96ull * 1024ull * 1024ull;
unsigned long g_session_bytes = 0;
bool g_budget_hit = false;
constexpr size_t kDetailLineBytes = 32u;

struct LogFile {
    FILE *fp;
    char path[320];
    unsigned long bytes;
};

struct CaptureState {
    bool active;
    iap2_parser parser;
    char dir[256];
    char session[96];
    LogFile link;
    LogFile io;
    LogFile auth;
    LogFile identification;
    LogFile messages;
};

CaptureState g_capture = {};
pthread_mutex_t g_capture_mutex = PTHREAD_MUTEX_INITIALIZER;

__thread int g_suppress_hook = 0;

typedef int (*libusb_transfer_fn)(void *, unsigned char, unsigned char *, int,
                                  int *, unsigned int);
typedef ssize_t (*read_fn)(int, void *, size_t);
typedef ssize_t (*write_fn)(int, const void *, size_t);
typedef ssize_t (*send_fn)(int, const void *, size_t, int);
typedef ssize_t (*recv_fn)(int, void *, size_t, int);

read_fn g_real_read = nullptr;
write_fn g_real_write = nullptr;
send_fn g_real_send = nullptr;
recv_fn g_real_recv = nullptr;
libusb_transfer_fn g_real_bulk = nullptr;
libusb_transfer_fn g_real_interrupt = nullptr;
void *g_libusb_handle = nullptr;

void *resolve_next_or_noload(const char *name, void *own_shim,
                             const char *soname, const char *abspath,
                             void **handle_cache)
{
    void *p = dlsym(RTLD_NEXT, name);
    if (p && p != own_shim) return p;

    if (handle_cache && !*handle_cache) {
        if (soname) *handle_cache = dlopen(soname, RTLD_NOW | RTLD_NOLOAD);
        if (!*handle_cache && abspath)
            *handle_cache = dlopen(abspath, RTLD_NOW | RTLD_NOLOAD);
    }
    if (handle_cache && *handle_cache) p = dlsym(*handle_cache, name);
    return (p && p != own_shim) ? p : nullptr;
}

bool mkdir_one(const char *path)
{
    if (!path || !*path) return false;
    if (mkdir(path, 0755) == 0) return true;
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool mkdir_p(const char *path)
{
    if (!path || !*path) return false;
    char tmp[256];
    const size_t length = strlen(path);
    if (length >= sizeof(tmp)) return false;
    memcpy(tmp, path, length + 1);

    for (size_t i = 1; i < length; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (!mkdir_one(tmp)) return false;
            tmp[i] = '/';
        }
    }
    return mkdir_one(tmp);
}

void timestamp(char *out, size_t size)
{
    struct timeval tv;
    struct tm tm_value;
    gettimeofday(&tv, nullptr);
    localtime_r(&tv.tv_sec, &tm_value);
    const size_t used =
        strftime(out, size, "%Y-%m-%d %H:%M:%S", &tm_value);
    if (used < size) {
        snprintf(out + used, size - used, ".%03ld",
                 static_cast<long>(tv.tv_usec / 1000));
    }
}

bool open_log(LogFile *log_file, const char *dir, const char *name)
{
    if (!log_file || !dir || !name) return false;
    const int n = snprintf(log_file->path, sizeof(log_file->path), "%s/%s",
                           dir, name);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(log_file->path)) return false;
    log_file->fp = fopen(log_file->path, "a");
    if (log_file->fp) setvbuf(log_file->fp, nullptr, _IOLBF, 0);
    log_file->bytes = 0;
    return log_file->fp != nullptr;
}

void close_log(LogFile *log_file)
{
    if (log_file && log_file->fp) {
        fflush(log_file->fp);
        fclose(log_file->fp);
        log_file->fp = nullptr;
    }
}

void rotate_if_needed(LogFile *log_file)
{
    if (!log_file || !log_file->fp || log_file->bytes < kLogLimit) return;

    fflush(log_file->fp);
    fclose(log_file->fp);
    log_file->fp = nullptr;

    char old_path[sizeof(log_file->path) + 8];
    snprintf(old_path, sizeof(old_path), "%s.1", log_file->path);
    unlink(old_path);
    rename(log_file->path, old_path);

    log_file->fp = fopen(log_file->path, "a");
    if (log_file->fp) setvbuf(log_file->fp, nullptr, _IOLBF, 0);
    log_file->bytes = 0;
}

// [AU] Total size of the regular files directly in dir (the log folder is flat).
unsigned long long dir_usage(const char *dir)
{
    unsigned long long total = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    char path[512];
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
            total += static_cast<unsigned long long>(st.st_size);
    }
    closedir(d);
    return total;
}

void log_line(LogFile *log_file, const char *fmt, ...)
{
    if (!log_file || !log_file->fp || g_budget_hit) return;
    rotate_if_needed(log_file);
    if (!log_file->fp) return;
    if (g_session_bytes >= kSessionBudget) {
        // [AU] Session budget used up: say so once, then log nothing more.
        g_budget_hit = true;
        fprintf(log_file->fp, "capture stopped: session size limit (%lu bytes)\n",
                kSessionBudget);
        fflush(log_file->fp);
        return;
    }
    const unsigned long before = log_file->bytes;

    char now[40];
    timestamp(now, sizeof(now));
    int n = fprintf(log_file->fp, "%s ", now);
    if (n > 0) log_file->bytes += static_cast<unsigned long>(n);

    va_list ap;
    va_start(ap, fmt);
    n = vfprintf(log_file->fp, fmt, ap);
    va_end(ap);
    if (n > 0) log_file->bytes += static_cast<unsigned long>(n);

    n = fputc('\n', log_file->fp);
    if (n != EOF) ++log_file->bytes;
    fflush(log_file->fp);
    g_session_bytes += log_file->bytes - before;
}

void hex_dump(LogFile *log_file, const char *label, const uint8_t *data,
              size_t length)
{
    if (!log_file || !log_file->fp || !data) return;
    if (length == 0) {
        log_line(log_file, "%s <empty>", label);
        return;
    }

    size_t offset = 0;
    while (offset < length) {
        const size_t line_length =
            length - offset < kDetailLineBytes ? length - offset
                                               : kDetailLineBytes;
        char line[kDetailLineBytes * 3 + 1];
        size_t pos = 0;
        for (size_t i = 0; i < line_length; ++i) {
            const int n = snprintf(line + pos, sizeof(line) - pos, "%02x ",
                                   data[offset + i]);
            if (n <= 0 || pos + static_cast<size_t>(n) >= sizeof(line)) break;
            pos += static_cast<size_t>(n);
        }
        if (pos > 0) line[pos - 1] = '\0';
        log_line(log_file, "%s +%04zx %s", label, offset, line);
        offset += line_length;
    }
}

void make_text_preview(const uint8_t *data, size_t length, char *out,
                       size_t out_size)
{
    if (!out || out_size == 0) return;
    size_t pos = 0;
    for (size_t i = 0; i < length && pos + 1 < out_size; ++i) {
        const uint8_t c = data[i];
        if (c == 0) break;
        if (c >= 0x20 && c <= 0x7e) {
            out[pos++] = static_cast<char>(c);
        } else if (c == '\n' || c == '\r' || c == '\t') {
            out[pos++] = ' ';
        } else {
            out[pos++] = '.';
        }
    }
    out[pos] = '\0';
}

const char *direction_name(iap2_direction direction)
{
    return direction == IAP2_DIRECTION_INBOUND ? "in" : "out";
}

void log_tlvs(LogFile *log_file, const iap2_event *event)
{
    if (!log_file || !event || !event->message) return;
    size_t cursor = 0;
    iap2_tlv tlv;
    int rc = 0;
    while ((rc = iap2_tlv_next(event->message, event->message_size, &cursor,
                               &tlv)) == 1) {
        char preview[161];
        make_text_preview(tlv.data, tlv.data_length, preview, sizeof(preview));
        log_line(log_file,
                 "TLV id=0x%04x length=%u data=%zu text=\"%s\"",
                 static_cast<unsigned>(tlv.id),
                 static_cast<unsigned>(tlv.length),
                 tlv.data_length, preview);
    }
    if (rc < 0) log_line(log_file, "TLV walk stopped: malformed/truncated at %zu",
                         cursor);
}

// [AU] Route guidance (0x52xx): one line per message with every top-level
// parameter id and its data length, plus the value of 1/2/4/8-byte (numeric)
// parameters. Text parameters (road names, instructions) show only their
// length. This shows which fields the iPhone fills in - e.g. whether any
// carries a speed limit - without dumping strings.
void log_route_guidance_fields(LogFile *log_file, const iap2_event *event)
{
    if (!log_file || !event || !event->message) return;
    char line[1024];
    size_t pos = 0;
    size_t cursor = 0;
    iap2_tlv tlv;
    int rc = 0;
    line[0] = '\0';
    while ((rc = iap2_tlv_next(event->message, event->message_size, &cursor,
                               &tlv)) == 1 && pos < sizeof(line) - 48) {
        int n;
        const size_t dl = tlv.data_length;
        if (dl == 1 || dl == 2 || dl == 4 || dl == 8) {
            unsigned long long v = 0;
            for (size_t i = 0; i < dl; ++i) v = (v << 8) | tlv.data[i];
            n = snprintf(line + pos, sizeof(line) - pos, " %u:%zu=%llu",
                         static_cast<unsigned>(tlv.id), dl, v);
        } else {
            n = snprintf(line + pos, sizeof(line) - pos, " %u:%zu",
                         static_cast<unsigned>(tlv.id), dl);
        }
        if (n <= 0) break;
        pos += static_cast<size_t>(n);
        if (pos >= sizeof(line)) { pos = sizeof(line) - 1; break; }
    }
    log_line(log_file, "RG_FIELDS id=0x%04x n=%u%s%s",
             static_cast<unsigned>(event->message_id),
             static_cast<unsigned>(event->parameter_count), line,
             rc < 0 ? " (malformed tail)" : "");
}

bool is_auth_message(uint16_t id)
{
    return id >= 0xAA00 && id <= 0xAA15;
}

bool is_identification_message(uint16_t id)
{
    return id >= 0x1D00 && id <= 0x1D06;
}

void log_message_detail(LogFile *log_file, const char *kind,
                        const iap2_event *event)
{
    const char *name = iap2_control_message_name(event->message_id);
    const char *source = iap2_control_message_source(event->message_id);
    log_line(log_file,
             "BEGIN %s dir=%s link_len=%u seq=%u ack=%u sid=%u "
             "msg=\"%s\" id=0x%04x msg_len=%u tlvs=%u src=%s",
             kind, direction_name(event->direction),
             static_cast<unsigned>(event->link.packet_length),
             static_cast<unsigned>(event->link.sequence),
             static_cast<unsigned>(event->link.acknowledgement),
             static_cast<unsigned>(event->link.session_id), name,
             static_cast<unsigned>(event->message_id),
             static_cast<unsigned>(event->message_length),
             static_cast<unsigned>(event->parameter_count), source);
    hex_dump(log_file, "BODY", event->message, event->message_size);
    log_tlvs(log_file, event);
    log_line(log_file, "END %s", kind);
}

// ===== [AU] CarPlay lanes, stage 1: identify patch with automatic rollback =====
// The hook rewrites ipoddev's outbound IdentificationInformation so the iPhone
// sends LaneGuidanceInformation (lane_patch.h), and logs the lanes it receives.
// ipoddev itself does not know 0x5204; if that (or the patched identify) makes
// sessions fail, the patch switches itself off:
//   * IdentificationRejected after a patched identify -> off at once;
//   * a patched session that dies before it has been up g_lane_healthy_s
//     after IdentificationAccepted counts as a failure (the "pending" mark
//     survives in lane_state); kLaneMaxFails in a row -> off;
//   * one healthy session resets the count.
// "Off" = a lanes_off file next to the logs (copied to the stick with them);
// without the patch the hook is the passive capture it was before.
// IPODDEV_LANE_HEALTHY_S overrides it for the host test only.
long g_lane_healthy_s = 120;
constexpr int kLaneMaxFails = 3;
bool g_lane_on = false;          // patch allowed in this process
bool g_lane_patched = false;     // identify patched in this process
bool g_lane_accepted = false;
bool g_lane_healthy = false;
long g_lane_accept_t = 0;
int g_lane_fails = 0;
unsigned long g_lane_msgs = 0;

void lane_path(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", g_capture.dir, name);
}

// Caller holds g_capture_mutex or runs before capture starts; file I/O must
// not be seen by our own write() hook.
void lane_write_state(int fails, int pending)
{
    const int prev = g_suppress_hook;
    g_suppress_hook = 1;
    char path[320], tmp[330];
    lane_path(path, sizeof(path), "lane_state");
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "fails=%d pending=%d t=%ld\n", fails, pending,
                static_cast<long>(time(nullptr)));
        fclose(f);
        rename(tmp, path);
    }
    g_suppress_hook = prev;
}

void lane_disable(const char *why)
{
    const int prev = g_suppress_hook;
    g_suppress_hook = 1;
    char path[320];
    lane_path(path, sizeof(path), "lanes_off");
    FILE *f = fopen(path, "w");
    if (f) { fprintf(f, "%s (t=%ld)\n", why, static_cast<long>(time(nullptr))); fclose(f); }
    g_suppress_hook = prev;
    g_lane_on = false;
    log_line(&g_capture.messages, "LANE patch switched OFF: %s", why);
    log_line(&g_capture.link, "LANE patch switched OFF: %s", why);
}

void lane_init()
{
    const char *hs = getenv("IPODDEV_LANE_HEALTHY_S");
    if (hs && *hs) g_lane_healthy_s = atol(hs);
    char path[320];
    lane_path(path, sizeof(path), "lanes_off");
    struct stat st;
    if (stat(path, &st) == 0) {
        log_line(&g_capture.link, "LANE patch off (lanes_off present)");
        return;
    }
    int fails = 0, pending = 0;
    lane_path(path, sizeof(path), "lane_state");
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "fails=%d pending=%d", &fails, &pending) != 2) { fails = 0; pending = 0; }
        fclose(f);
    }
    if (pending) ++fails;        // the last patched session never became healthy
    g_lane_fails = fails;
    lane_write_state(fails, 0);
    if (fails >= kLaneMaxFails) {
        lane_disable("patched sessions failed 3 times in a row");
        return;
    }
    g_lane_on = true;
    log_line(&g_capture.link, "LANE patch armed (earlier failures in a row: %d)", fails);
}

// A patched identify went out (called from write(), outside the parser).
void lane_note_patched(size_t from, size_t to)
{
    const int prev = g_suppress_hook;
    g_suppress_hook = 1;
    pthread_mutex_lock(&g_capture_mutex);
    g_lane_patched = true;
    lane_write_state(g_lane_fails, 1);
    log_line(&g_capture.messages, "LANE_PATCH IdentificationInformation %zu -> %zu bytes "
             "(+0x5204, +lane guidance params)", from, to);
    log_line(&g_capture.identification, "LANE_PATCH IdentificationInformation %zu -> %zu bytes",
             from, to);
    pthread_mutex_unlock(&g_capture_mutex);
    g_suppress_hook = prev;
}

// ---- [AU] stage 2: hand the lanes to the HUD patch (jciCARPLAY) ----------
// A one-line text file in /tmp (lane_format), replaced atomically. Rewritten
// on every change and at least every 2 s while the session runs, so the HUD
// side can treat an old file as "no lanes" (e.g. after ipoddev died).
constexpr int kLaneSets = 8;
lane_set g_sets[kLaneSets];
bool g_set_valid[kLaneSets] = {};
int g_rg_state = -1, g_rg_lane_idx = 0, g_rg_lane_show = 0;
int g_rg_visible = -1;           // 0x5201 param 15 (VisibleInApp), -1 = not seen yet
char g_rg_road[LANE_ROAD_MAX + 1] = "";   // [AU 0.3.11] 0x5201 param 3 (CurrentRoadName)
char g_lane_file[256] = "/tmp/cphud-cp-lanes";
char g_lane_last[512] = "";
long g_lane_last_t = 0;

void lane_publish(bool force)
{
    const long now = static_cast<long>(time(nullptr));
    const bool show = g_rg_lane_show == 1 && g_rg_lane_idx >= 0 &&
                      g_rg_lane_idx < kLaneSets && g_set_valid[g_rg_lane_idx];
    char line[512];
    lane_format(line, sizeof(line), 0, g_rg_state, show ? 1 : 0,
                show ? &g_sets[g_rg_lane_idx] : nullptr);
    lane_append_road(line, sizeof(line), g_rg_road);
    const bool changed = strcmp(line, g_lane_last) != 0;   // compared without the time
    if (!force && !changed && now - g_lane_last_t < 2) return;
    snprintf(g_lane_last, sizeof(g_lane_last), "%s", line);
    g_lane_last_t = now;
    lane_format(line, sizeof(line), now, g_rg_state, show ? 1 : 0,
                show ? &g_sets[g_rg_lane_idx] : nullptr);
    lane_append_road(line, sizeof(line), g_rg_road);
    const int prev = g_suppress_hook;
    g_suppress_hook = 1;
    char tmp[270];
    snprintf(tmp, sizeof(tmp), "%s.new", g_lane_file);
    FILE *f = fopen(tmp, "w");
    if (f) { fputs(line, f); fclose(f); rename(tmp, g_lane_file); }
    g_suppress_hook = prev;
    if (changed) log_line(&g_capture.messages, "LANE_HUD %s", line);
}

// Drops every stored lane set (they belong to a route that is no longer shown).
void lane_forget_sets(const char *why)
{
    bool any = false;
    for (int i = 0; i < kLaneSets; ++i) { any = any || g_set_valid[i]; g_set_valid[i] = false; }
    if (any) log_line(&g_capture.messages, "LANE sets dropped: %s", why);
}

// Every control message (parser callback, g_capture_mutex held).
void lane_on_message(const iap2_event *event)
{
    const uint16_t id = event->message_id;
    const bool in = event->direction == IAP2_DIRECTION_INBOUND;
    if (in && g_lane_patched && id == 0x1D02 && !g_lane_accepted) {
        g_lane_accepted = true;
        g_lane_accept_t = static_cast<long>(time(nullptr));
        log_line(&g_capture.messages, "LANE identify with lanes ACCEPTED by the iPhone");
    }
    if (in && g_lane_patched && id == 0x1D03) {
        lane_disable("IdentificationRejected after the lane patch");
    }
    if (g_lane_accepted && !g_lane_healthy &&
        static_cast<long>(time(nullptr)) - g_lane_accept_t >= g_lane_healthy_s) {
        g_lane_healthy = true;
        g_lane_fails = 0;
        lane_write_state(0, 0);
        log_line(&g_capture.messages, "LANE session healthy (%lds after accept, %lu lane msgs)",
                 g_lane_healthy_s, g_lane_msgs);
    }
    if (in && id == LANE_MSG_LANE_GUIDANCE_INFO) {
        ++g_lane_msgs;
        char text[768];
        const int lanes = lane_decode(event->message, event->message_size, text, sizeof(text));
        log_line(&g_capture.messages, "LANES n=%d%s", lanes, text);
        lane_set s;
        if (lane_parse(event->message, event->message_size, &s) > 0 &&
            s.index >= 0 && s.index < kLaneSets) {
            g_sets[s.index] = s;
            g_set_valid[s.index] = true;
        }
        lane_publish(false);
    }
    // [AU 0.3.6] 0.3.5 also dropped the lane sets on 0x5202 maneuver 0 and on a VisibleInApp
    // flip. On the car (2026-11-17, Google Maps / Amap) every route start or recalc sends the
    // lane sets BEFORE both, so the lanes of the whole route were lost. The route state does
    // it right: each start or recalc passes state 0 (no route) before its lane sets, which
    // forgets the old ones (below); Waze's route on 2026-11-13 started the same way.
    if (in && id == 0x5201) {
        // RouteGuidanceUpdate: 1 = route state, 3 = current road name, 15 = VisibleInApp,
        // 16 = lane set to show, 18 = show now. Partial updates leave out fields: keep the
        // last known values.
        size_t cursor = 0;
        iap2_tlv tlv;
        int visible = g_rg_visible;
        char road[sizeof(g_rg_road)];
        bool road_seen = false;
        while (iap2_tlv_next(event->message, event->message_size, &cursor, &tlv) == 1) {
            if (tlv.id == 3) {               // UTF-8, NUL-terminated
                size_t n = 0;
                while (n < tlv.data_length && n < sizeof(road) - 1 && tlv.data[n]) ++n;
                memcpy(road, tlv.data, n);
                road[n] = '\0';
                road_seen = true;
            }
            else if (tlv.id == 1 && tlv.data_length == 1) g_rg_state = tlv.data[0];
            else if (tlv.id == 15 && tlv.data_length == 1) visible = tlv.data[0];
            else if (tlv.id == 16 && tlv.data_length == 2) g_rg_lane_idx = (tlv.data[0] << 8) | tlv.data[1];
            else if (tlv.id == 18 && tlv.data_length == 1) g_rg_lane_show = tlv.data[0];
        }
        // VisibleInApp is only logged: it flips 1 -> 0 inside every route start burst,
        // after that route's lane sets have arrived.
        if (visible != g_rg_visible) {
            if (g_rg_visible != -1)
                log_line(&g_capture.messages, "RG VisibleInApp %d -> %d", g_rg_visible, visible);
            g_rg_visible = visible;
        }
        if (road_seen && strcmp(road, g_rg_road) != 0) {
            // Street names only (no position): shows what the HUD strip can use.
            log_line(&g_capture.messages, "RG current road \"%s\"", road);
            memcpy(g_rg_road, road, sizeof(g_rg_road));
        }
        if (g_rg_state == 0) {                      // no route: forget its lane sets
            lane_forget_sets("no route");
            g_rg_lane_show = 0;
            g_rg_road[0] = '\0';
        }
        lane_publish(false);
    }
}

void capture_event(void *, const iap2_event *event)
{
    if (!event || !g_capture.active) return;

    switch (event->kind) {
        case IAP2_EVENT_LINK_PACKET:
            log_line(&g_capture.link,
                     "LINK dir=%s packet=%s len=%u ctrl=0x%02x(%s) "
                     "seq=%u ack=%u sid=%u payload=%u hdr_ok=%u payload_ok=%u",
                     direction_name(event->direction),
                     iap2_control_flag_name(event->link.control),
                     static_cast<unsigned>(event->link.packet_length),
                     static_cast<unsigned>(event->link.control),
                     iap2_control_flag_name(event->link.control),
                     static_cast<unsigned>(event->link.sequence),
                     static_cast<unsigned>(event->link.acknowledgement),
                     static_cast<unsigned>(event->link.session_id),
                     static_cast<unsigned>(event->link.payload_length),
                     static_cast<unsigned>(event->link.header_checksum_ok),
                     static_cast<unsigned>(
                         event->link.payload_checksum_present
                             ? event->link.payload_checksum_ok
                             : 1));
            break;

        case IAP2_EVENT_LINK_SYNC:
            log_line(&g_capture.link,
                     "LINK_SYNC dir=%s version=%u max_outstanding=%u "
                     "max_receive=%u retransmit_ms=%u cumack_ms=%u "
                     "max_retransmit=%u max_cumack=%u sessions=%zu",
                     direction_name(event->direction),
                     static_cast<unsigned>(event->sync.link_version),
                     static_cast<unsigned>(
                         event->sync.max_outstanding_packets),
                     static_cast<unsigned>(
                         event->sync.max_received_packet_length),
                     static_cast<unsigned>(
                         event->sync.retransmission_timeout_ms),
                     static_cast<unsigned>(
                         event->sync.cumulative_ack_timeout_ms),
                     static_cast<unsigned>(
                         event->sync.max_retransmissions),
                     static_cast<unsigned>(event->sync.max_cumulative_acks),
                     event->sync.session_count);
            for (size_t i = 0; i < event->sync.session_count; ++i) {
                log_line(
                    &g_capture.link,
                    "LINK_SESSION index=%zu id=%u type=%u(%s) version=%u",
                    i, static_cast<unsigned>(event->sync.session_ids[i]),
                    static_cast<unsigned>(event->sync.session_types[i]),
                    iap2_session_type_name(event->sync.session_types[i]),
                    static_cast<unsigned>(event->sync.session_versions[i]));
            }
            if (event->error) {
                log_line(&g_capture.link, "LINK_SYNC error=\"%s\"",
                         event->error);
            }
            break;

        case IAP2_EVENT_CONTROL_MESSAGE: {
            const char *name = iap2_control_message_name(event->message_id);
            log_line(&g_capture.messages,
                     "MSG dir=%s id=0x%04x name=\"%s\" len=%u "
                     "link_len=%u seq=%u ack=%u sid=%u tlvs=%u",
                     direction_name(event->direction),
                     static_cast<unsigned>(event->message_id), name,
                     static_cast<unsigned>(event->message_length),
                     static_cast<unsigned>(event->link.packet_length),
                     static_cast<unsigned>(event->link.sequence),
                     static_cast<unsigned>(event->link.acknowledgement),
                     static_cast<unsigned>(event->link.session_id),
                     static_cast<unsigned>(event->parameter_count));
            if (is_auth_message(event->message_id)) {
                log_message_detail(&g_capture.auth, "AUTH", event);
            }
            if (is_identification_message(event->message_id)) {
                log_message_detail(&g_capture.identification, "IDENT", event);
            }
            if ((event->message_id & 0xFF00u) == 0x5200u) {
                log_route_guidance_fields(&g_capture.messages, event);
            }
            lane_on_message(event);
            break;
        }

        case IAP2_EVENT_SESSION_PAYLOAD:
            log_line(&g_capture.messages,
                     "SESSION_DATA dir=%s sid=%u type=%u(%s) known=%u "
                     "len=%zu link_len=%u",
                     direction_name(event->direction),
                     static_cast<unsigned>(event->link.session_id),
                     static_cast<unsigned>(event->session_type),
                     iap2_session_type_name(event->session_type),
                     static_cast<unsigned>(event->session_type_known),
                     event->message_size,
                     static_cast<unsigned>(event->link.packet_length));
            break;

        case IAP2_EVENT_RAW_PROBE:
            log_line(&g_capture.link, "RAW_PROBE dir=%s bytes=%zu",
                     direction_name(event->direction), event->packet_size);
            hex_dump(&g_capture.link, "PROBE", event->packet,
                     event->packet_size);
            break;

        case IAP2_EVENT_STREAM_ERROR:
            log_line(&g_capture.link, "ERROR dir=%s text=\"%s\" bytes=%zu",
                     direction_name(event->direction),
                     event->error ? event->error : "unknown",
                     event->packet_size);
            break;
    }
}

bool basename_is_ipoddev(const char *cmdline)
{
    if (!cmdline || !*cmdline) return false;
    const char *space = strchr(cmdline, ' ');
    const size_t length = space ? static_cast<size_t>(space - cmdline)
                                : strlen(cmdline);
    const char *base = cmdline;
    for (size_t i = 0; i < length; ++i) {
        if (cmdline[i] == '/') base = cmdline + i + 1;
    }
    const size_t base_length = length - static_cast<size_t>(base - cmdline);
    static const char target[] = "ipoddev_full_auth";
    return base_length == sizeof(target) - 1 &&
           memcmp(base, target, sizeof(target) - 1) == 0;
}

int read_cmdline(char *out, size_t out_size)
{
    if (!out || out_size == 0) return 0;
    out[0] = '\0';
    const int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const ssize_t n = read(fd, out, out_size - 1);
    close(fd);
    if (n <= 0) return 0;
    for (ssize_t i = 0; i < n; ++i) {
        if (out[i] == '\0') out[i] = ' ';
    }
    out[n] = '\0';
    return static_cast<int>(n);
}

void feed_capture(iap2_direction direction, iap2_transport transport,
                  const void *data, size_t length)
{
    if (!g_capture.active || !data || length == 0) return;

    const int previous_suppress = g_suppress_hook;
    g_suppress_hook = 1;
    if (previous_suppress == 0) {
        log_line(&g_capture.io, "IO transport=%u dir=%s bytes=%zu",
                 static_cast<unsigned>(transport),
                 direction_name(direction), length);
    }
    pthread_mutex_lock(&g_capture_mutex);
    iap2_parser_feed(&g_capture.parser, direction, transport, data, length,
                     capture_event, nullptr);
    pthread_mutex_unlock(&g_capture_mutex);
    g_suppress_hook = previous_suppress;
}

}  // namespace

extern "C" CAPTURE_EXPORT int
libusb_bulk_transfer(void *dev_handle, unsigned char endpoint,
                     unsigned char *data, int length, int *transferred,
                     unsigned int timeout)
{
    if (!g_real_bulk) {
        g_real_bulk = reinterpret_cast<libusb_transfer_fn>(
            resolve_next_or_noload(
                "libusb_bulk_transfer",
                reinterpret_cast<void *>(&libusb_bulk_transfer),
                "libusb-1.0.so.0", "/lib/libusb-1.0.so.0",
                &g_libusb_handle));
    }
    if (!g_real_bulk) {
        if (transferred) *transferred = 0;
        return -1;
    }

    const int rc = g_real_bulk(dev_handle, endpoint, data, length, transferred,
                               timeout);
    if (g_capture.active && data && transferred && *transferred > 0 &&
        *transferred <= length) {
        feed_capture((endpoint & 0x80u) ? IAP2_DIRECTION_INBOUND
                                        : IAP2_DIRECTION_OUTBOUND,
                     IAP2_TRANSPORT_USB_BULK, data,
                     static_cast<size_t>(*transferred));
    }
    return rc;
}

extern "C" CAPTURE_EXPORT int
libusb_interrupt_transfer(void *dev_handle, unsigned char endpoint,
                          unsigned char *data, int length, int *transferred,
                          unsigned int timeout)
{
    if (!g_real_interrupt) {
        g_real_interrupt = reinterpret_cast<libusb_transfer_fn>(
            resolve_next_or_noload(
                "libusb_interrupt_transfer",
                reinterpret_cast<void *>(&libusb_interrupt_transfer),
                "libusb-1.0.so.0", "/lib/libusb-1.0.so.0",
                &g_libusb_handle));
    }
    if (!g_real_interrupt) {
        if (transferred) *transferred = 0;
        return -1;
    }

    const int rc = g_real_interrupt(dev_handle, endpoint, data, length,
                                    transferred, timeout);
    if (g_capture.active && data && transferred && *transferred > 0 &&
        *transferred <= length) {
        feed_capture((endpoint & 0x80u) ? IAP2_DIRECTION_INBOUND
                                        : IAP2_DIRECTION_OUTBOUND,
                     IAP2_TRANSPORT_USB_INTERRUPT, data,
                     static_cast<size_t>(*transferred));
    }
    return rc;
}

extern "C" CAPTURE_EXPORT ssize_t read(int fd, void *buffer, size_t count)
{
    if (!g_real_read) {
        g_real_read = reinterpret_cast<read_fn>(resolve_next_or_noload(
            "read", reinterpret_cast<void *>(&read), nullptr, nullptr, nullptr));
    }
    if (!g_real_read) return -1;
    const ssize_t n = g_real_read(fd, buffer, count);
    if (g_capture.active && g_suppress_hook == 0 && n > 0) {
        feed_capture(IAP2_DIRECTION_INBOUND, IAP2_TRANSPORT_LIBC_READ_WRITE,
                     buffer, static_cast<size_t>(n));
    }
    return n;
}

extern "C" CAPTURE_EXPORT ssize_t write(int fd, const void *buffer,
                                        size_t count)
{
    if (!g_real_write) {
        g_real_write = reinterpret_cast<write_fn>(resolve_next_or_noload(
            "write", reinterpret_cast<void *>(&write), nullptr, nullptr,
            nullptr));
    }
    if (!g_real_write) return -1;
    // [AU] lanes stage 1: the one outbound IdentificationInformation link
    // packet is sent patched (lane_patch.h). ipoddev writes each link packet
    // whole, so `count` is exactly one packet; anything else is untouched.
    const uint8_t *b = static_cast<const uint8_t *>(buffer);
    if (g_capture.active && g_lane_on && g_suppress_hook == 0 && b &&
        count >= 16 && count <= 4000 && b[0] == 0xFF && b[1] == 0x5A) {
        uint8_t patched[4096];
        const size_t nl = lane_patch_identify(b, count, patched, sizeof(patched));
        if (nl) {
            const ssize_t pn = g_real_write(fd, patched, nl);
            if (pn == static_cast<ssize_t>(nl)) {
                lane_note_patched(count, nl);
                feed_capture(IAP2_DIRECTION_OUTBOUND, IAP2_TRANSPORT_LIBC_READ_WRITE,
                             patched, nl);
                return static_cast<ssize_t>(count);  // ipoddev sees its own packet sent
            }
            if (pn < 0) return pn;
            errno = EIO;                             // short write: let ipoddev retry
            return -1;
        }
    }
    const ssize_t n = g_real_write(fd, buffer, count);
    if (g_capture.active && g_suppress_hook == 0 && n > 0) {
        feed_capture(IAP2_DIRECTION_OUTBOUND, IAP2_TRANSPORT_LIBC_READ_WRITE,
                     buffer, static_cast<size_t>(n));
    }
    return n;
}

extern "C" CAPTURE_EXPORT ssize_t send(int fd, const void *buffer,
                                       size_t count, int flags)
{
    if (!g_real_send) {
        g_real_send = reinterpret_cast<send_fn>(resolve_next_or_noload(
            "send", reinterpret_cast<void *>(&send), nullptr, nullptr, nullptr));
    }
    if (!g_real_send) return -1;
    const ssize_t n = g_real_send(fd, buffer, count, flags);
    if (g_capture.active && g_suppress_hook == 0 && n > 0) {
        feed_capture(IAP2_DIRECTION_OUTBOUND, IAP2_TRANSPORT_LIBC_READ_WRITE,
                     buffer, static_cast<size_t>(n));
    }
    return n;
}

extern "C" CAPTURE_EXPORT ssize_t recv(int fd, void *buffer, size_t count,
                                       int flags)
{
    if (!g_real_recv) {
        g_real_recv = reinterpret_cast<recv_fn>(resolve_next_or_noload(
            "recv", reinterpret_cast<void *>(&recv), nullptr, nullptr, nullptr));
    }
    if (!g_real_recv) return -1;
    const ssize_t n = g_real_recv(fd, buffer, count, flags);
    if (g_capture.active && g_suppress_hook == 0 && n > 0) {
        feed_capture(IAP2_DIRECTION_INBOUND, IAP2_TRANSPORT_LIBC_READ_WRITE,
                     buffer, static_cast<size_t>(n));
    }
    return n;
}

__attribute__((constructor)) static void on_load()
{
    char cmdline[512];
    if (read_cmdline(cmdline, sizeof(cmdline)) <= 0 ||
        !basename_is_ipoddev(cmdline)) {
        return;
    }

    iap2_parser_init(&g_capture.parser);

    const char *configured = getenv("IPODDEV_IAP2_LOG_DIR");
    const char *base = (configured && *configured)
                           ? configured
                           : "/data_persist/iap2-hook/logs";
    if (!mkdir_p(base)) {
        base = "/tmp/iap2-hook/logs";
        if (!mkdir_p(base)) return;
    }

    snprintf(g_capture.dir, sizeof(g_capture.dir), "%s", base);
    // The directory quota gates capture files only. Lane state and the HUD
    // hand-off must still work when previous drives have filled the quota.
    if (dir_usage(base) < kDirBudget) {
        snprintf(g_capture.session, sizeof(g_capture.session), "pid%d-%ld",
                 static_cast<int>(getpid()), static_cast<long>(time(nullptr)));

        char name[160];
        snprintf(name, sizeof(name), "%s-link.log", g_capture.session);
        open_log(&g_capture.link, g_capture.dir, name);
        snprintf(name, sizeof(name), "%s-io.log", g_capture.session);
        open_log(&g_capture.io, g_capture.dir, name);
        snprintf(name, sizeof(name), "%s-auth.log", g_capture.session);
        open_log(&g_capture.auth, g_capture.dir, name);
        snprintf(name, sizeof(name), "%s-identification.log", g_capture.session);
        open_log(&g_capture.identification, g_capture.dir, name);
        snprintf(name, sizeof(name), "%s-messages.log", g_capture.session);
        open_log(&g_capture.messages, g_capture.dir, name);

        log_line(&g_capture.link,
                 "HOOK loaded pid=%d ppid=%d cmdline=\"%s\" parser=iAP2 "
                 "transport=libusb+read/write log_dir=\"%s\"",
                 static_cast<int>(getpid()), static_cast<int>(getppid()), cmdline,
                 g_capture.dir);
    }
    lane_init();
    {   // [AU] HUD hand-off file: start with "no route, no lanes"
        const char *lf = getenv("IPODDEV_LANE_FILE");
        if (lf && *lf) snprintf(g_lane_file, sizeof(g_lane_file), "%s", lf);
        lane_publish(true);
    }
    g_capture.active = true;
}

__attribute__((destructor)) static void on_unload()
{
    if (!g_capture.active) return;
    const int previous_suppress = g_suppress_hook;
    g_suppress_hook = 1;
    log_line(&g_capture.link, "HOOK unloading pid=%d", static_cast<int>(getpid()));
    pthread_mutex_lock(&g_capture_mutex);
    // [AU 0.2.1] ipoddev exits normally when the phone goes away (an i-stop
    // restart drops the USB link: every early end on 2026-11-13 lined up with an
    // engine restart to the second). A crash would not get here, so a clean exit
    // is not a lane failure: clear the pending mark, keep the count as it was.
    // [AU] session over: tell the HUD side there is no route / no lanes now
    g_rg_state = -1; g_rg_lane_show = 0;
    lane_publish(true);
    if (g_lane_patched && !g_lane_healthy) {
        lane_write_state(g_lane_fails, 0);
        log_line(&g_capture.messages, "LANE session ended cleanly before %lds: not counted as a failure",
                 g_lane_healthy_s);
    }
    close_log(&g_capture.link);
    close_log(&g_capture.io);
    close_log(&g_capture.auth);
    close_log(&g_capture.identification);
    close_log(&g_capture.messages);
    pthread_mutex_unlock(&g_capture_mutex);
    g_capture.active = false;
    g_suppress_hook = previous_suppress;
}
