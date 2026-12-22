/* SPDX-License-Identifier: AGPL-3.0-or-later
 * hicar-view: shows an H.264 stream on the CMU screen with the unit's own VPU decoder and
 * v4l overlay sink, built like the unit's CarPlay / Android Auto players
 * (libCarPlayPlatformScreen.so, libaap_vdplayer.so):
 *     appsrc ! capsfilter video/x-h264,width,height,framerate ! vpudec ! mfw_v4lsink sync=false
 * CarPlay sets vpudec low latency and frame-plus; so does this.
 *
 * Input: stdin, or --file: repeated BE32 length || one access unit (Annex-B), as the HiCar
 * probe writes them into the pipe (and as the stick's test clip is stored).
 *
 *   hicar-view [--file F] [--seconds S] [--width W] [--height H] [--fps N] [--log F]
 *              [--gui-alpha N]          (10.2: fb0's global alpha while playing, -1 = leave it)
 *   hicar-view --restore-gui [--log F]     (10.2: fb0 back to per-pixel alpha, nothing else)
 *              [--decoder E --sink E]   (tests: e.g. identity / fakesink where there is no VPU)
 *
 * 10.2: the video goes to the overlay (fb1, UYVY), and on i.MX6 the unit's GUI (fb0, 32 bpp with
 * per-pixel alpha) is blended over it: car run 020 played both stages without an error and nothing
 * showed. The unit's own players get a transparent GUI page; this one sets fb0's global alpha
 * (MXCFB_SET_GBL_ALPHA, 0 = fully transparent) while it plays and switches global alpha off again
 * at the end (back to per-pixel alpha), also on SIGTERM / SIGINT.
 *
 * Exit status: 0 frames were pushed and GStreamer reported no error; 2 the pipeline could not
 * be built or started; 3 GStreamer reported an error while playing; 4 no frame came in.
 * A separate process on purpose: if the decoder or the sink misbehaves, the probe goes on.
 * Built against the toolchain's GStreamer 0.10.36 headers, linked to the unit's own libraries.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <dbus/dbus.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>

static FILE *logf_;
static struct timespec t0;

static double since(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - t0.tv_sec) + (double)(t.tv_nsec - t0.tv_nsec) / 1e9;
}

static void lg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void lg(const char *fmt, ...)
{
    va_list ap; FILE *f = logf_ ? logf_ : stderr;
    fprintf(f, "[%8.3f] view: ", since());
    va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f); fflush(f);
    if (logf_) fsync(fileno(logf_));
}

/* i.MX framebuffer: global alpha of the GUI plane (linux/mxcfb.h is not in the toolchain) */
struct mxcfb_gbl_alpha { int enable; int alpha; };
#define MXCFB_SET_GBL_ALPHA _IOW('F', 0x21, struct mxcfb_gbl_alpha)
static volatile int gui_changed;

/* enable = 1: the GUI plane at alpha (0 transparent .. 255 opaque); enable = 0: per-pixel again */
static int gui_alpha(int enable, int alpha, int quiet)
{
    struct mxcfb_gbl_alpha a; int fd = open("/dev/fb0", O_RDWR), r;
    if (fd < 0) { if (!quiet) lg("fb0: %s (GUI alpha not changed)", strerror(errno)); return -1; }
    a.enable = enable; a.alpha = alpha;
    r = ioctl(fd, MXCFB_SET_GBL_ALPHA, &a);
    if (!quiet) lg("fb0 global alpha %s%s: %s", enable ? "on, " : "off (per-pixel alpha again)",
                   enable ? (alpha == 0 ? "0 (GUI transparent)" : "set") : "", r ? strerror(errno) : "ok");
    close(fd);
    return r;
}

static void on_signal(int sig)
{
    if (gui_changed) gui_alpha(0, 255, 1);   /* async-signal-safe: open / ioctl / close only */
    signal(sig, SIG_DFL);
    raise(sig);
}

/* what the frame buffers look like (before / after: does the sink leave them changed?) */
static void fb_info(const char *when)
{
    int i;
    for (i = 0; i < 3; i++) {
        char dev[16]; struct fb_var_screeninfo v; int fd;
        snprintf(dev, sizeof dev, "/dev/fb%d", i);
        if ((fd = open(dev, O_RDONLY)) < 0) continue;
        if (ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0)
            lg("%s: %s %ux%u virtual %ux%u offset %u,%u bpp %u nonstd %u activate %u", when, dev, v.xres, v.yres,
               v.xres_virtual, v.yres_virtual, v.xoffset, v.yoffset, v.bits_per_pixel, v.nonstd, v.activate);
        close(fd);
    }
}

/* set a property whatever its type (boolean / integer / enum), and say what happened */
static void set_prop(GstElement *e, const char *name, int value)
{
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), name);
    GType t;
    if (!ps) { lg("%s has no property %s", GST_OBJECT_NAME(e), name); return; }
    t = G_PARAM_SPEC_VALUE_TYPE(ps);
    if (t == G_TYPE_BOOLEAN) g_object_set(G_OBJECT(e), name, value ? TRUE : FALSE, NULL);
    else if (t == G_TYPE_INT || t == G_TYPE_UINT || G_TYPE_IS_ENUM(t)) g_object_set(G_OBJECT(e), name, value, NULL);
    else { lg("%s.%s has type %s: not set", GST_OBJECT_NAME(e), name, g_type_name(t)); return; }
    lg("%s.%s = %d (%s)", GST_OBJECT_NAME(e), name, value, g_type_name(t));
}

/* bus messages: returns 1 on error, 2 on EOS */
static int drain_bus(GstBus *bus, GstElement *pipe)
{
    GstMessage *m; int r = 0;
    while ((m = gst_bus_pop(bus))) {
        GError *err = NULL; gchar *dbg = NULL;
        switch (GST_MESSAGE_TYPE(m)) {
        case GST_MESSAGE_ERROR:
            gst_message_parse_error(m, &err, &dbg);
            lg("GST ERROR from %s: %s (%s)", GST_OBJECT_NAME(GST_MESSAGE_SRC(m)), err ? err->message : "?", dbg ? dbg : "");
            r = 1; break;
        case GST_MESSAGE_WARNING:
            gst_message_parse_warning(m, &err, &dbg);
            lg("gst warning from %s: %s (%s)", GST_OBJECT_NAME(GST_MESSAGE_SRC(m)), err ? err->message : "?", dbg ? dbg : "");
            break;
        case GST_MESSAGE_EOS: lg("end of stream"); if (!r) r = 2; break;
        case GST_MESSAGE_STATE_CHANGED:
            if (GST_MESSAGE_SRC(m) == GST_OBJECT(pipe)) {
                GstState o, n, p; gst_message_parse_state_changed(m, &o, &n, &p);
                lg("pipeline %s -> %s", gst_element_state_get_name(o), gst_element_state_get_name(n));
            }
            break;
        default: break;
        }
        if (err) g_error_free(err);
        g_free(dbg);
        gst_message_unref(m);
    }
    return r;
}

/* read exactly n bytes, waiting at most ms per chunk: 1 ok, 0 eof, -1 timeout */
static int read_full(int fd, unsigned char *p, size_t n, int ms)
{
    size_t got = 0;
    while (got < n) {
        struct pollfd q = { fd, POLLIN, 0 }; ssize_t k;
        int r = poll(&q, 1, got ? 5000 : ms);   /* once a unit has started, wait for the rest */
        if (r == 0) return got ? 0 : -1;
        if (r < 0) { if (errno == EINTR) continue; return 0; }
        k = read(fd, p + got, n - got);
        if (k == 0) return 0;
        if (k < 0) { if (errno == EINTR || errno == EAGAIN) continue; return 0; }
        got += (size_t)k;
    }
    return 1;
}

/* ---- 12: audio mode -------------------------------------------------------------------------
 * The phone's music as ADTS AAC frames (same BE32 length framing on stdin), played with the unit's
 * own decoder to an ALSA device of the unit's mixer:
 *     appsrc ! aacparse ! beepdec ! audioconvert ! audioresample ! alsasink device=D
 * (12.2) The element names: runs 024 / 12.1 asked for "mfw_gst_aacdec", which is the plugin's file
 * name; the elements are beepdec (libmfw_gst_beep.so) and mfw_aacdecoder (libmfw_gst_aacdec.so).
 * Both decode run 023's AAC under qemu. --decoder takes a list; the first that links is used.
 * Before playing, the stream's audio focus is taken from the unit's audio manager the way the
 * unit's own usb-audio-request tool does it (com.xsembedded.service.AudioManagement on the service
 * bus: openSession(busName, objectPath, "Cabin"), registerAudioStream(sid, S, S, "Media", 0),
 * requestAudioFocus(sid, 0), audioActive(sid, 1)); the manager then opens that stream's mixer input
 * (audioMgr_ControlLogic_JCI: MLENT -> entertainmentMuxMlIn, the ALSA card entertainmentMl). At the
 * end, also after SIGTERM: audioActive(sid, 0), abandonAudioFocus, closeSession. The connection is
 * held for the whole time, so the manager sees the client until it lets go. Notify signals logged. */
static DBusConnection *am;
static int am_sid = -1, am_req_code = -99, am_focus;
static int am_transient;
static char am_notes[300];
static volatile sig_atomic_t stop_req;
static int volume_watch, volume_visible, volume_pending;
static int volume_known[16], volume_levels[16];
static double volume_until, volume_reveal_at;
/* 8: the reveal waits this long, so the GUI has drawn its own volume bar and the home screen
 * script (hicar-button.js) has cleared the rest of the GUI around it: the bar then shows over
 * HiCar's picture, as over CarPlay and Android Auto, instead of the whole home screen. */
#define VOLUME_DELAY 0.2
#define AM_DEST "com.xsembedded.service.AudioManagement"
#define AM_PATH "/com/xse/service/AudioManagement/AudioApplication"
#define AM_IF   "com.xsembedded.ServiceProvider"
#define AM_NAME "com.jci.cphud_hicar"
#define AM_OBJ  "/com/jci/cphud_hicar"

static void on_stop(int sig) { (void)sig; stop_req = 1; }

/* 10: one VPU user at a time among HiCar's and CarLife's viewers (both are this program). Car run 040:
 * after CarLife's first long session every later viewer, HiCar's too, failed with "mem allocation
 * failed" until the unit restarted (3 VPU instances at most). The video viewer takes an flock on a
 * file in /tmp before the decoder opens and keeps it to its end; the kernel lets go of it when the
 * process ends however it ends, so a lock is never left behind. The next viewer waits for it (up to
 * --vpu-wait s), so a new decoder never opens while the last one is still closing. The stock Android
 * Auto and CarPlay players do not use this lock (user: leave them as they are). */
static void vpu_holders(void)   /* which processes have /dev/mxc_vpu open */
{
    DIR *proc = opendir("/proc");
    struct dirent *e;
    int found = 0;
    if (!proc) return;
    while ((e = readdir(proc))) {
        char path[64], link[64], comm[32] = "?";
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s/fd", e->d_name);
        DIR *fds = opendir(path);
        if (!fds) continue;
        struct dirent *f;
        while ((f = readdir(fds))) {
            char fdpath[96];
            snprintf(fdpath, sizeof fdpath, "%s/%s", path, f->d_name);
            ssize_t n = readlink(fdpath, link, sizeof link - 1);
            if (n <= 0) continue;
            link[n] = 0;
            if (strcmp(link, "/dev/mxc_vpu")) continue;
            snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
            FILE *c = fopen(path, "r");
            if (c) { if (fgets(comm, sizeof comm, c)) comm[strcspn(comm, "\n")] = 0; fclose(c); }
            lg("VPU open in pid %s (%s)", e->d_name, comm);
            found++;
            break;
        }
        closedir(fds);
    }
    closedir(proc);
    if (!found) lg("VPU open in no process");
}

/* 0: locked (the fd stays open to the end), 1: stopped while waiting, -1: still held after `wait` s */
static int vpu_lock(const char *path, int wait)
{
    if (!path || !strcmp(path, "-")) return 0;
    int fd = open(path, O_RDWR | O_CREAT, 0666);
    if (fd >= 0) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (fd < 0) { lg("VPU lock %s: %s (going on without it)", path, strerror(errno)); return 0; }
    double t0 = since();
    int said = 0;
    while (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno != EWOULDBLOCK && errno != EINTR) { lg("VPU lock: %s (going on without it)", strerror(errno)); return 0; }
        if (!said) {
            char pid[16] = "?";
            ssize_t n = lseek(fd, 0, SEEK_SET) == 0 ? read(fd, pid, sizeof pid - 1) : -1;
            pid[n > 0 ? n : 1] = 0;
            pid[strcspn(pid, "\n")] = 0;
            lg("VPU lock: held by viewer pid %s, waiting up to %d s", pid, wait);
            said = 1;
        }
        if (stop_req) return 1;
        if (since() - t0 >= wait) { vpu_holders(); return -1; }
        usleep(100000);
    }
    char pid[16];
    int n = snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    if (ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, pid, n) != n) {}
    if (said) lg("VPU lock: free after %.1f s", since() - t0);
    else lg("VPU lock: taken");
    return 0;   /* fd deliberately left open: the lock goes with the process */
}

/* 7: video mode. Car run 030: the probe hid HiCar three times (SIGTERM to the viewer, once while it was
 * still starting); the next two viewers could not start (set PLAYING: failure) and the unit restarted
 * about 10 s later. The kernel allows 3 VPU instances (mxc_vpu_mempool.max_instances=3), and SIGTERM
 * used to end the viewer at once, without taking the pipeline down. Now the GUI comes back at once
 * (async-signal-safe: open / ioctl / close) and the main loop stops and sets the pipeline to NULL,
 * which closes the decoder. */
static void on_term(int sig)
{
    (void)sig;
    if (gui_changed) { gui_alpha(0, 255, 1); gui_changed = 0; }
    stop_req = 1;
}

/* one call to the audio manager: logs the reply; *sid gets a leading int32 (openSession);
 * returns the (iss) errCode of the reply, -1 when there was no reply */
static int am_call(const char *method, int *sid, int first_type, ...)
{
    DBusMessage *m = dbus_message_new_method_call(AM_DEST, AM_PATH, AM_IF, method), *r; DBusError e; va_list ap;
    DBusMessageIter it; char desc[300] = ""; size_t o = 0; int code = -1;
    if (!m) return -1;
    va_start(ap, first_type);
    if (!dbus_message_append_args_valist(m, first_type, ap)) { va_end(ap); dbus_message_unref(m); lg("AM %s: cannot build the call", method); return -1; }
    va_end(ap);
    dbus_error_init(&e);
    r = dbus_connection_send_with_reply_and_block(am, m, 5000, &e);
    dbus_message_unref(m);
    if (!r) { lg("AM %s: no answer (%s: %s)", method, e.name ? e.name : "?", e.message ? e.message : "?"); dbus_error_free(&e); return -1; }
    if (dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_ERROR) {
        lg("AM %s: error %s", method, dbus_message_get_error_name(r) ? dbus_message_get_error_name(r) : "?");
        dbus_message_unref(r); return -1;
    }
    if (dbus_message_iter_init(r, &it)) do {
        int t = dbus_message_iter_get_arg_type(&it);
        if (t == DBUS_TYPE_INT32) {
            dbus_int32_t v; dbus_message_iter_get_basic(&it, &v);
            if (sid && *sid < 0) *sid = (int)v;
            if (o < sizeof desc) o += (size_t)snprintf(desc + o, sizeof desc - o, "int32 %d ", (int)v);
        } else if (t == DBUS_TYPE_STRUCT) {
            DBusMessageIter s; int k = 0; dbus_message_iter_recurse(&it, &s);
            do {
                int st = dbus_message_iter_get_arg_type(&s);
                if (st == DBUS_TYPE_INT32) { dbus_int32_t v; dbus_message_iter_get_basic(&s, &v); if (!k) code = (int)v;
                    if (o < sizeof desc) o += (size_t)snprintf(desc + o, sizeof desc - o, "(%d", (int)v); }
                else if (st == DBUS_TYPE_STRING) { const char *v; dbus_message_iter_get_basic(&s, &v);
                    if (o < sizeof desc) o += (size_t)snprintf(desc + o, sizeof desc - o, ", \"%.80s\"", v); }
                k++;
            } while (dbus_message_iter_next(&s));
            if (o < sizeof desc) o += (size_t)snprintf(desc + o, sizeof desc - o, ") ");
        }
    } while (dbus_message_iter_next(&it));
    lg("AM %s -> %s", method, desc[0] ? desc : "(nothing)");
    dbus_message_unref(r);
    return code;
}

/* 12.3: car run 025: the typed openSession was refused ("openSession"). The unit's own client
 * library (libjciamclient.so) goes through the generic method instead:
 *     Request(methodName s, arguments s) -> result s      (arguments and result are JSON)
 * am_json is set once that works, and the later calls go the same way. Returns the result string
 * (to free), NULL when there was no answer. */
static int am_json;
static char *am_req(const char *method, const char *json)
{
    DBusMessage *m = dbus_message_new_method_call(AM_DEST, AM_PATH, AM_IF, "Request"), *r; DBusError e; const char *res = NULL; char *out = NULL;
    if (!m) return NULL;
    if (!dbus_message_append_args(m, DBUS_TYPE_STRING, &method, DBUS_TYPE_STRING, &json, DBUS_TYPE_INVALID)) { dbus_message_unref(m); return NULL; }
    dbus_error_init(&e);
    r = dbus_connection_send_with_reply_and_block(am, m, 5000, &e);
    dbus_message_unref(m);
    if (!r) { lg("AM Request %s %s: no answer (%s: %s)", method, json, e.name ? e.name : "?", e.message ? e.message : "?"); dbus_error_free(&e); return NULL; }
    if (dbus_message_get_args(r, &e, DBUS_TYPE_STRING, &res, DBUS_TYPE_INVALID) && res) out = strdup(res);
    else { lg("AM Request %s: reply without a string (%s)", method, e.message ? e.message : "?"); dbus_error_free(&e); }
    lg("AM Request %s %s -> %s", method, json, out ? out : "(nothing)");
    dbus_message_unref(r);
    return out;
}

/* a number after "key": in a JSON text, def when it is not there */
static int json_int(const char *j, const char *key, int def)
{
    char k[48]; const char *p;
    if (!j) return def;
    snprintf(k, sizeof k, "\"%s\"", key);
    if (!(p = strstr(j, k))) return def;
    p += strlen(k);
    while (*p == ' ' || *p == ':' || *p == '"') p++;
    return (*p == '-' || (*p >= '0' && *p <= '9')) ? atoi(p) : def;
}

static void am_focus_event(const char *json)
{
    if (am_sid < 0 || json_int(json, "sessionId", -1) != am_sid) return;
    const char *state = strstr(json, "\"newFocus\"");
    if (!state) return;
    state += sizeof "\"newFocus\"" - 1;
    state += strspn(state, " \t\r\n:");
    if (!strncmp(state, "\"gained\"", sizeof "\"gained\"" - 1)) am_focus = 1;
    else if (!strncmp(state, "\"lost\"", sizeof "\"lost\"" - 1)) am_focus = -1;
}

/* The CMU sends VolumeStatus with [zone, "VOLUME", level]. Reveal its own
 * popup briefly while a level changes; the video pipeline continues to run. */
static void volume_event(const char *json)
{
    const char *params = strstr(json, "\"params\"");
    int zone, level, consumed = 0;
    if (!params || sscanf(params + 8, " : [ %d , \"VOLUME\" , %d ] %n", &zone, &level, &consumed) != 2 ||
        !consumed || zone < 0 || zone >= 16 || level < 0 || level > 65535) return;
    int changed = volume_known[zone] ? level != volume_levels[zone] : since() > 1.5;
    volume_known[zone] = 1;
    volume_levels[zone] = level;
    if (!changed) return;
    if (!volume_visible && !volume_pending) {
        volume_pending = 1;
        volume_reveal_at = since() + VOLUME_DELAY;
    }
    volume_until = since() + 1.25 + (volume_visible ? 0 : VOLUME_DELAY);
    lg("VOLUME popup: zone=%d level=%d", zone, level);
}

/* Notify signals (and anything else queued) */
static void am_poll(void)
{
    DBusMessage *m;
    if (!am) return;
    dbus_connection_read_write(am, 0);
    while ((m = dbus_connection_pop_message(am))) {
        const char *a = NULL, *b = NULL;
        if (dbus_message_is_signal(m, AM_IF, "Notify") && dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &a, DBUS_TYPE_STRING, &b, DBUS_TYPE_INVALID)) {
            if (volume_watch) {
                if (!strcmp(a, "VolumeStatus")) volume_event(b);
                dbus_message_unref(m);
                continue;
            }
            if (!strcmp(a, "audioFocusChangeEvent")) am_focus_event(b);
            if (strcmp(a, "XM_SerialNumber_Response")) {   /* run 027: that one every 2 s, unrelated */
                lg("AM Notify: %s %.200s", a, b);
                if (strlen(am_notes) + strlen(a) + 3 < sizeof am_notes) { if (am_notes[0]) strcat(am_notes, ", "); strcat(am_notes, a); }
            }
        } else if (dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_METHOD_CALL) {
            /* 12.4: the manager calls its clients back at the busName / objectPath of openSession (the unit's
             * own clients register an object for onAudioFocusChange / onRequestAudioFocusResult): logged and
             * answered, through Request(name, JSON) -> "{}" like the service side, or with an empty reply */
            DBusMessage *r = dbus_message_new_method_return(m); const char *mem = dbus_message_get_member(m), *ok = "{}";
            if (!dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &a, DBUS_TYPE_STRING, &b, DBUS_TYPE_INVALID)) {
                a = NULL; b = NULL;
                dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &a, DBUS_TYPE_INVALID);
            }
            lg("AM calls us: %s.%s %s %.200s", dbus_message_get_interface(m) ? dbus_message_get_interface(m) : "-", mem ? mem : "-", a ? a : "", b ? b : "");
            if (a && b && !strcmp(a, "onAudioFocusChange")) am_focus_event(b);
            if (mem && strlen(am_notes) + strlen(mem) + 4 < sizeof am_notes) { if (am_notes[0]) strcat(am_notes, ", "); strcat(am_notes, mem); }
            if (a && strlen(am_notes) + strlen(a) + 4 < sizeof am_notes && b) { strcat(am_notes, ":"); strcat(am_notes, a); }
            if (r) {
                if (mem && !strcmp(mem, "Request")) dbus_message_append_args(r, DBUS_TYPE_STRING, &ok, DBUS_TYPE_INVALID);
                dbus_connection_send(am, r, NULL); dbus_connection_flush(am); dbus_message_unref(r);
            }
        }
        dbus_message_unref(m);
    }
}

static int am_await_focus(int required)
{
    if (required && am_req_code != 0) return 0;
    double end = since() + (required ? 2 : 1);
    while (since() < end) {
        am_poll();
        if (required && (am_focus || stop_req)) break;
        usleep(50000);
    }
    return !required || (am_focus > 0 && !stop_req);
}

static int am_connect(const char *addr)
{
    DBusError e;
    dbus_error_init(&e);
    am = dbus_connection_open_private(addr, &e);
    if (!am || !dbus_bus_register(am, &e)) {
        lg("AM: cannot reach the bus %s (%s)", addr, e.message ? e.message : "?");
        if (am) { dbus_connection_close(am); dbus_connection_unref(am); am = NULL; }
        dbus_error_free(&e);
        return 0;
    }
    dbus_connection_set_exit_on_disconnect(am, FALSE);
    return 1;
}

static void am_open(const char *addr, const char *stream, int require_focus)
{
    DBusError e; int r; const char *bn, *op = AM_OBJ, *dest = "Cabin", *type = "Media"; dbus_int32_t sid, fz = 0, rq = 0, one = 1;
    if (!strcmp(stream, "Navi")) { type = "InfoMix"; fz = 1; }
    if (!strcmp(stream, "SYSVR")) { type = "VR"; fz = 1; }
    am_transient = fz;
    if (!am_connect(addr)) return;
    dbus_error_init(&e);
    /* 7: car run 030: the music player started while a navigation prompt's player held AM_NAME, fell back
     * to its unique name (":1.177"), and the manager refused that one (ERR_BUS_NAME, "Malformed bus
     * name"): 258 s of music without focus, not heard. Each stream has its own well-known name now, and
     * a taken one gets a number (the service bus lets anyone own any name). */
    {
        static char name[64]; int k;
        const char *base = fz ? (!strcmp(stream, "SYSVR") ? AM_NAME "_vr" : AM_NAME "_navi") : AM_NAME;
        bn = NULL;
        for (k = 1; k <= 8 && !bn; k++) {
            if (k == 1) snprintf(name, sizeof name, "%s", base);
            else snprintf(name, sizeof name, "%s_%d", base, k);
            r = dbus_bus_request_name(am, name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &e);
            if (dbus_error_is_set(&e)) { lg("AM: name %s: %s", name, e.message); dbus_error_free(&e); continue; }
            if (r == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) bn = name;
            else lg("AM: name %s is taken", name);
        }
        if (!bn) { bn = dbus_bus_get_unique_name(am); lg("AM: no well-known name free, using %s", bn); }
    }
    dbus_bus_add_match(am, "type='signal',interface='" AM_IF "',member='Notify'", &e);
    if (dbus_error_is_set(&e)) { lg("AM: Notify match: %s", e.message); dbus_error_free(&e); }
    am_call("openSession", &am_sid, DBUS_TYPE_STRING, &bn, DBUS_TYPE_STRING, &op, DBUS_TYPE_STRING, &dest, DBUS_TYPE_INVALID);
    if (am_sid < 0) {   /* 12.3: the way the unit's own client library does it */
        char j[400], *res;
        snprintf(j, sizeof j, "{\"busName\":\"%s\",\"objectPath\":\"%s\",\"destination\":\"%s\"}", bn, op, dest);
        if ((res = am_req("openSession", j))) { am_sid = json_int(res, "sessionId", -1); free(res); }
        if (am_sid >= 0) { am_json = 1; lg("AM: session %d through Request (JSON)", am_sid); }
    }
    if (am_sid < 0) { lg("AM: no session%s", require_focus ? "" : ": playing without focus"); return; }
    sid = am_sid;
    if (am_json) {
        char j[400], *res;
        snprintf(j, sizeof j, "{\"sessionId\":%d,\"streamName\":\"%s\",\"streamModeName\":\"%s\",\"streamType\":\"%s\",\"focusType\":\"%s\"}", am_sid, stream, stream, type, fz ? "transient" : "permanent");
        res = am_req("registerAudioStream", j);
        int registered = res && json_int(res, "errCode", 0) == 0;
        free(res);
        if (require_focus && !registered) return;
        snprintf(j, sizeof j, "{\"sessionId\":%d,\"requestType\":\"request\"}", am_sid);
        if ((res = am_req("requestAudioFocus", j))) { am_req_code = json_int(res, "errCode", 0); free(res); }
        if (!am_await_focus(require_focus)) return;
        snprintf(j, sizeof j, "{\"sessionId\":%d,\"playing\":true}", am_sid);
        free(am_req("audioActive", j));
        return;
    }
    int registered = am_call("registerAudioStream", NULL, DBUS_TYPE_INT32, &sid, DBUS_TYPE_STRING, &stream, DBUS_TYPE_STRING, &stream,
                             DBUS_TYPE_STRING, &type, DBUS_TYPE_INT32, &fz, DBUS_TYPE_INVALID);
    if (require_focus && registered != 0) return;
    am_req_code = am_call("requestAudioFocus", NULL, DBUS_TYPE_INT32, &sid, DBUS_TYPE_INT32, &rq, DBUS_TYPE_INVALID);
    if (!am_await_focus(require_focus)) return;
    am_call("audioActive", NULL, DBUS_TYPE_INT32, &sid, DBUS_TYPE_INT32, &one, DBUS_TYPE_INVALID);
}

static void am_close(void)
{
    dbus_int32_t sid = am_sid, zero = 0; const char *why = "HiCar probe done";
    if (!am) return;
    if (am_sid >= 0 && am_json) {   /* 12.3 */
        char j[200];
        snprintf(j, sizeof j, "{\"sessionId\":%d,\"playing\":false}", am_sid); free(am_req("audioActive", j));
        snprintf(j, sizeof j, "{\"sessionId\":%d,\"reason\":\"%s\"}", am_sid, why); free(am_req("abandonAudioFocus", j));
        snprintf(j, sizeof j, "{\"sessionId\":%d}", am_sid); free(am_req("closeSession", j));
        { double end = since() + (am_transient ? 0.15 : 1.5); while (since() < end) { am_poll(); usleep(50000); } }
    } else if (am_sid >= 0) {
        am_call("audioActive", NULL, DBUS_TYPE_INT32, &sid, DBUS_TYPE_INT32, &zero, DBUS_TYPE_INVALID);
        am_call("abandonAudioFocus", NULL, DBUS_TYPE_INT32, &sid, DBUS_TYPE_STRING, &why, DBUS_TYPE_INVALID);
        am_call("closeSession", NULL, DBUS_TYPE_INT32, &sid, DBUS_TYPE_INVALID);
        am_poll();
        { double end = since() + 1.5; while (since() < end) { am_poll(); usleep(50000); } }   /* 12.2: the unit's own source coming back */
    }
    dbus_connection_close(am); dbus_connection_unref(am); am = NULL;
}

/* set a string property if the element has it */
static void set_str(GstElement *e, const char *name, const char *value)
{
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), name);
    if (!ps || G_PARAM_SPEC_VALUE_TYPE(ps) != G_TYPE_STRING) { lg("%s has no string property %s", GST_OBJECT_NAME(e), name); return; }
    g_object_set(G_OBJECT(e), name, value, NULL);
    lg("%s.%s = \"%s\"", GST_OBJECT_NAME(e), name, value);
}

/* 9: 10^(db/20) without libm (|db| <= 20: the series converges well within 30 terms) */
static double db_factor(double db)
{
    double x = db * 0.11512925464970229, term = 1, sum = 1; int n;
    for (n = 1; n < 30; n++) { term *= x / n; sum += term; }
    return sum;
}

int main(int argc, char **argv)
{
    const char *file = NULL, *logname = NULL, *decoder = NULL, *sinkname = NULL; int galpha = -1; const char *vpu_lock_path = "/tmp/cphud-vpu.lock"; int vpu_wait = 10; int seconds = 20, width = 800, height = 480, fps = 30, i, fd = 0;
    const char *audio = NULL, *am_stream = "MLENT", *am_bus = "unix:path=/tmp/dbus_service_socket";   /* 12 */
    GstElement *pipe, *src, *filter, *dec, *sink, *parse = NULL, *conv = NULL, *res = NULL; GstBus *bus; GstCaps *caps; char cs[128];
    long long frames = 0, bytes = 0; int err = 0, eos = 0, real_dec, pcm = 0; double first = -1;
    int pcm_rate = 48000, pcm_channels = 2, require_focus = 0, volume_popup = 0;
    double gain_db = 0; GstElement *vol = NULL;   /* 9: --gain-db, the music's level against CarPlay */
    static unsigned char au[4 << 20];

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--file") && v) { file = v; i++; }
        else if (!strcmp(a, "--log") && v) { logname = v; i++; }
        else if (!strcmp(a, "--seconds") && v) { seconds = atoi(v); i++; }
        else if (!strcmp(a, "--width") && v) { width = atoi(v); i++; }
        else if (!strcmp(a, "--height") && v) { height = atoi(v); i++; }
        else if (!strcmp(a, "--fps") && v) { fps = atoi(v); i++; }
        else if (!strcmp(a, "--decoder") && v) { decoder = v; i++; }
        else if (!strcmp(a, "--gui-alpha") && v) { galpha = atoi(v); i++; }
        else if (!strcmp(a, "--restore-gui")) {   /* per-pixel alpha on fb0 again (after a viewer that did not end well) */
            if (i + 2 < argc && !strcmp(argv[i + 1], "--log")) logf_ = fopen(argv[i + 2], "a");
            return gui_alpha(0, 255, 0) ? 1 : 0;
        }
        else if (!strcmp(a, "--sink") && v) { sinkname = v; i++; }
        else if (!strcmp(a, "--audio") && v) { audio = v; i++; }            /* 12: ALSA device, audio mode */
        else if (!strcmp(a, "--am-stream") && v) { am_stream = v; i++; }    /* 12: "-" = no focus */
        else if (!strcmp(a, "--am-bus") && v) { am_bus = v; i++; }
        else if (!strcmp(a, "--pcm")) pcm = 1;                              /* 12.1: S16LE 48 kHz stereo, no decoder */
        else if ((!strcmp(a, "--pcm-rate") || !strcmp(a, "--pcm-channels")) && v) {
            char *end;
            long number = strtol(v, &end, 10);
            if (*v == '\0' || *end != '\0') return 2;
            if (!strcmp(a, "--pcm-rate") && (number == 8000 || number == 16000 || number == 22050 ||
                number == 24000 || number == 32000 || number == 44100 || number == 48000)) pcm_rate = number;
            else if (!strcmp(a, "--pcm-channels") && (number == 1 || number == 2)) pcm_channels = number;
            else return 2;
            i++;
        }
        else if (!strcmp(a, "--gain-db") && v) {   /* 9: decoded audio scaled by this many dB (-20 .. +6) */
            char *end; double g = strtod(v, &end);
            if (*v == '\0' || *end != '\0' || g < -20 || g > 6) return 2;
            gain_db = g; i++;
        }
        else if (!strcmp(a, "--require-focus")) require_focus = 1;
        else if (!strcmp(a, "--volume-popup")) volume_popup = 1;
        else if (!strcmp(a, "--vpu-lock") && v) { vpu_lock_path = v; i++; }   /* 10: "-" = none */
        else if (!strcmp(a, "--vpu-wait") && v) { vpu_wait = atoi(v); i++; if (vpu_wait < 0 || vpu_wait > 60) { fprintf(stderr, "hicar-view: --vpu-wait 0..60\n"); return 2; } }
        else if (!strcmp(a, "--version")) { puts("hicar-view 10"); return 0; }
        else if (!strcmp(a, "--plugins")) {   /* 12.2: every element the unit's registry has, with its class */
            GList *l, *pl; int np = 0, nf = 0;
            if (i + 2 < argc && !strcmp(argv[i + 1], "--log")) logf_ = fopen(argv[i + 2], "a");
            gst_init(NULL, NULL);
            pl = gst_registry_get_plugin_list(gst_registry_get_default());
            for (l = pl; l; l = l->next) {
                GstPlugin *p = GST_PLUGIN(l->data); GList *fl, *f;
                np++;
                lg("plugin %s (%s)", gst_plugin_get_name(p), gst_plugin_get_filename(p) ? gst_plugin_get_filename(p) : "-");
                fl = gst_registry_get_feature_list_by_plugin(gst_registry_get_default(), gst_plugin_get_name(p));
                for (f = fl; f; f = f->next)
                    if (GST_IS_ELEMENT_FACTORY(f->data)) {
                        GstElementFactory *ef = GST_ELEMENT_FACTORY(f->data); nf++;
                        lg("  element %s: %s", GST_PLUGIN_FEATURE_NAME(ef), gst_element_factory_get_klass(ef));
                    }
                gst_plugin_feature_list_free(fl);
            }
            gst_plugin_list_free(pl);
            lg("RESULT LISTED: %d plugin(s), %d element(s)", np, nf);
            return 0;
        }
        else { fprintf(stderr, "usage: hicar-view [--file F] [--seconds S] [--width W] [--height H] [--fps N] [--log F]\n"
                               "       hicar-view --audio ALSA-DEVICE [--am-stream NAME|-] [--am-bus ADDR] [--gain-db DB] [--file F] [--seconds S] [--log F]\n"); return 2; }
    }
    if (!decoder) decoder = audio ? "beepdec,mfw_aacdecoder" : "vpudec";
    if (!sinkname) sinkname = audio ? "alsasink" : "mfw_v4lsink";
    real_dec = audio ? strcmp(decoder, "identity") != 0 : !strcmp(decoder, "vpudec");   /* tests use identity, then no conversion */
    if (logname) logf_ = fopen(logname, "a");
    if (file && (fd = open(file, O_RDONLY)) < 0) { lg("%s: %s", file, strerror(errno)); return 4; }
    if (!audio) pcm = 0;
    unsigned pcm_bytes_per_second = pcm_rate * pcm_channels * 2;
    char format[64];
    if (pcm && (pcm_rate != 48000 || pcm_channels != 2))
        snprintf(format, sizeof format, "PCM S16LE %d Hz, %d channel(s)", pcm_rate, pcm_channels);
    else snprintf(format, sizeof format, "%s", pcm ? "PCM S16LE 48 kHz stereo" : "AAC");
    if (audio) lg("hicar-view 10 (audio, %s): %s to %s, focus %s, at most %d s", format,
                  file ? file : "stdin", audio, am_stream, seconds);
    else {
        signal(SIGTERM, on_term); signal(SIGINT, on_term);   /* 7: from the start, also while the pipeline is built */
        lg("hicar-view 10: %s, %dx%d@%d, at most %d s", file ? file : "stdin", width, height, fps, seconds); fb_info("before");
    }

    gst_init(NULL, NULL);
    pipe = gst_pipeline_new("hicar");
    src = gst_element_factory_make("appsrc", "src");
    filter = gst_element_factory_make("capsfilter", "inputformat");
    dec = pcm || audio ? NULL : gst_element_factory_make(decoder, "decoder");   /* audio: tried in turn below */
    sink = gst_element_factory_make(sinkname, audio ? "speaker" : "display");
    if (audio) {
        if (!pcm) parse = gst_element_factory_make("aacparse", "parse");
        if (pcm || real_dec) { conv = gst_element_factory_make("audioconvert", "convert"); res = gst_element_factory_make("audioresample", "resample"); }
    }
    if (!pipe || !src || !filter || (!audio && !dec) || !sink || (audio && !pcm && !parse) || ((pcm || (audio && real_dec)) && (!conv || !res))) {
        lg("cannot create %s", !pipe ? "the pipeline" : !src ? "appsrc" : !filter ? "capsfilter" : (!audio && !dec) ? decoder : !sink ? sinkname :
           (audio && !pcm && !parse) ? "aacparse" : "audioconvert / audioresample");
        if (audio) lg("RESULT SETUP_FAILED: cannot create %s", !sink ? sinkname : (!pcm && !parse) ? "aacparse" : "the pipeline elements");
        if (audio) {   /* 12.1: what the registry has (run 024: mfw_gst_aacdec missing on the unit too) */
            GList *l, *pl = gst_registry_get_plugin_list(gst_registry_get_default());
            for (l = pl; l; l = l->next) {
                GstPlugin *p = GST_PLUGIN(l->data); const char *n = gst_plugin_get_name(p), *f = gst_plugin_get_filename(p);
                if (strstr(n, "aac") || strstr(n, "mfw") || strstr(n, "alsa") || strstr(n, "audio"))
                    lg("registry: plugin %s (%s)%s", n, f ? f : "-", gst_plugin_is_loaded(p) ? " loaded" : "");
            }
            gst_plugin_list_free(pl);
        }
        return 2;
    }
    if (pcm) snprintf(cs, sizeof cs, "audio/x-raw-int,endianness=1234,signed=true,width=16,depth=16,rate=%d,channels=%d", pcm_rate, pcm_channels);
    else if (audio) snprintf(cs, sizeof cs, "audio/mpeg,mpegversion=4,stream-format=adts");
    else snprintf(cs, sizeof cs, "video/x-h264,width=%d,height=%d,framerate=%d/1", width, height, fps);
    caps = gst_caps_from_string(cs);
    g_object_set(G_OBJECT(filter), "caps", caps, NULL);
    gst_caps_unref(caps);
    set_prop(src, "is-live", 1);
    if (gain_db != 0 && (pcm || (audio && real_dec))) {   /* 9: after the resampler, on decoded samples */
        vol = gst_element_factory_make("volume", "gain");
        if (!vol) lg("GAIN: no volume element: %.1f dB not applied, the sound plays as it is", gain_db);
        else {
            g_object_set(G_OBJECT(vol), "volume", db_factor(gain_db), NULL);
            gst_bin_add(GST_BIN(pipe), vol);
            lg("GAIN: %.1f dB (x%.4f)", gain_db, db_factor(gain_db));
        }
    } else if (gain_db != 0) lg("GAIN: %.1f dB needs decoded audio: not applied", gain_db);
    if (pcm) {
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "device")) set_str(sink, "device", audio);
        else if (g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "location")) set_str(sink, "location", audio);
        set_prop(sink, "sync", 0);
        gst_bin_add_many(GST_BIN(pipe), src, filter, conv, res, sink, NULL);
        if (!gst_element_link_many(src, filter, conv, res, NULL)) { lg("cannot link PCM conversion"); return 2; }
        if (vol) {
            if (!gst_element_link(res, vol)) { lg("cannot link the gain"); return 2; }
            res = vol;   /* the gain is now the end of the conversion */
        }
        if (require_focus) {
            /* Match the PCM format already used with the CMU's entertainmentMl route. */
            caps = gst_caps_from_string("audio/x-raw-int,endianness=1234,signed=true,width=16,depth=16,rate=48000,channels=2");
            int linked = gst_element_link_filtered(res, sink, caps);
            gst_caps_unref(caps);
            if (!linked) { lg("cannot link 48 kHz stereo PCM to %s", sinkname); return 2; }
        } else if (!gst_element_link(res, sink)) { lg("cannot link PCM to %s", sinkname); return 2; }
    } else if (audio) {   /* 12.2: the decoders in turn, the first that links */
        char list[200], *t, *sv = NULL, tried[200] = ""; GstElement *after;
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "location")) set_str(sink, "location", audio);   /* tests: filesink */
        else if (real_dec || g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "device")) set_str(sink, "device", audio);
        set_prop(sink, "sync", 0);
        gst_bin_add_many(GST_BIN(pipe), src, filter, parse, sink, NULL);
        if (real_dec) gst_bin_add_many(GST_BIN(pipe), conv, res, NULL);
        if (!gst_element_link_many(src, filter, parse, NULL) ||
            (real_dec && (vol ? !gst_element_link_many(conv, res, vol, sink, NULL) : !gst_element_link_many(conv, res, sink, NULL)))) {
            lg("cannot link appsrc ! aacparse / audioconvert ! audioresample ! %s", sinkname);
            lg("RESULT SETUP_FAILED: cannot link the pipeline"); return 2;
        }
        after = real_dec ? conv : sink;
        snprintf(list, sizeof list, "%s", decoder);
        for (t = strtok_r(list, ",", &sv); t && !dec; t = strtok_r(NULL, ",", &sv)) {
            GstElement *d = gst_element_factory_make(t, "decoder");
            if (strlen(tried) + strlen(t) + 3 < sizeof tried) { if (tried[0]) strcat(tried, ", "); strcat(tried, t); }
            if (!d) { lg("decoder %s: no such element", t); continue; }
            gst_bin_add(GST_BIN(pipe), d);
            if (gst_element_link(parse, d) && gst_element_link(d, after)) { dec = d; lg("decoder %s", t); break; }
            lg("decoder %s: does not link", t);
            gst_element_unlink(parse, d);
            gst_bin_remove(GST_BIN(pipe), d);
        }
        if (!dec) {
            GList *l, *pl = gst_registry_get_plugin_list(gst_registry_get_default());   /* 12.1: what the registry has */
            for (l = pl; l; l = l->next) {
                GstPlugin *p = GST_PLUGIN(l->data); const char *n = gst_plugin_get_name(p), *f = gst_plugin_get_filename(p);
                if (strstr(n, "aac") || strstr(n, "mfw") || strstr(n, "beep") || strstr(n, "alsa") || strstr(n, "audio"))
                    lg("registry: plugin %s (%s)%s", n, f ? f : "-", gst_plugin_is_loaded(p) ? " loaded" : "");
            }
            gst_plugin_list_free(pl);
            lg("RESULT SETUP_FAILED: no AAC decoder (tried %s)", tried);
            gst_object_unref(pipe);
            return 2;
        }
    } else {
        set_prop(dec, "low-latency", 1);
        set_prop(dec, "frame-plus", 1);
        set_prop(sink, "sync", 0);
        gst_bin_add_many(GST_BIN(pipe), src, filter, dec, sink, NULL);
        if (!gst_element_link_many(src, filter, dec, sink, NULL)) { lg("cannot link appsrc ! capsfilter ! vpudec ! mfw_v4lsink"); return 2; }
    }
    bus = gst_element_get_bus(pipe);
    if (audio) {   /* 12: focus before the first sound; stop cleanly on SIGTERM (the probe ends us that way) */
        signal(SIGTERM, on_stop); signal(SIGINT, on_stop);
        if (strcmp(am_stream, "-")) am_open(am_bus, am_stream, require_focus);
        if (require_focus && (am_req_code != 0 || am_focus <= 0 || stop_req)) {
            lg("RESULT FOCUS_UNAVAILABLE: session %d, request %d", am_sid, am_req_code);
            am_close();
            gst_object_unref(bus);
            gst_object_unref(pipe);
            return 5;
        }
    }
    if (!audio) {   /* 10: one viewer on the VPU at a time */
        int l = vpu_lock(vpu_lock_path, vpu_wait);
        if (l < 0) {
            gst_object_unref(bus); gst_object_unref(pipe);
            lg("RESULT VPU_BUSY: another viewer still had the decoder after %d s", vpu_wait);
            return 2;
        }
    }
    if (!audio && stop_req) {   /* 7: asked to stop before the decoder was opened: leave the VPU alone */
        lg("asked to stop before playing");
        gst_object_unref(bus);
        gst_object_unref(pipe);
        lg("RESULT NO_INPUT: 0 access units, 0 bytes in 0.0 s (stopped before playing)");
        return 4;
    }
    {
        GstStateChangeReturn r = gst_element_set_state(pipe, GST_STATE_PLAYING);
        lg("set PLAYING: %s", r == GST_STATE_CHANGE_FAILURE ? "failure" : r == GST_STATE_CHANGE_ASYNC ? "async" :
           r == GST_STATE_CHANGE_NO_PREROLL ? "no preroll (live)" : "success");
        if (r == GST_STATE_CHANGE_FAILURE) {
            drain_bus(bus, pipe); gst_element_set_state(pipe, GST_STATE_NULL); am_close();
            if (audio) lg("RESULT SETUP_FAILED: could not start (%s %s)", sinkname, audio);
            else { vpu_holders(); lg("RESULT SETUP_FAILED: could not start (%s ! %s; the decoder may have no free VPU instance)", decoder, sinkname); }
            return 2;
        }
    }
    if (!audio && galpha >= 0 && galpha <= 255) {   /* 10.2: let the overlay show through the GUI */
        /* SIGTERM / SIGINT stay with on_term (7): GUI back at once, then the pipeline goes down */
        signal(SIGSEGV, on_signal); signal(SIGBUS, on_signal); signal(SIGABRT, on_signal);
        if (gui_alpha(1, galpha, 0) == 0) gui_changed = 1;
        if (gui_changed && galpha == 0 && volume_popup && am_connect(am_bus)) {
            DBusError e;
            dbus_error_init(&e);
            /* The CMU can broadcast Notify from a separate connection. */
            dbus_bus_add_match(am, "type='signal',interface='" AM_IF
                               "',member='Notify',arg0='VolumeStatus'", &e);
            volume_watch = !dbus_error_is_set(&e);
            if (!volume_watch) lg("VOLUME popup unavailable: %s", e.message);
            else lg("VOLUME popup: listening for VolumeStatus");
            dbus_error_free(&e);
        }
    }

    for (;;) {
        unsigned char h[4]; uint32_t n; int r; GstBuffer *b; GstFlowReturn fr;
        if ((r = drain_bus(bus, pipe)) == 1) { err = 1; break; }
        if (r == 2) { eos = 1; break; }
        if (first >= 0 && since() - first >= seconds) { lg("%d s %s", seconds, audio ? "played" : "shown"); break; }
        if (stop_req) { lg("asked to stop"); break; }
        am_poll();
        if (volume_pending && since() >= volume_reveal_at) {
            volume_pending = 0;
            if (stop_req || !gui_changed) ;   /* stopping: the GUI comes back anyway */
            else if (gui_alpha(0, 255, 1) != 0) lg("VOLUME popup: could not reveal GUI");
            else { volume_visible = 1; lg("VOLUME popup: GUI shown"); }
        }
        if (volume_visible && since() >= volume_until) {
            if (stop_req || !gui_changed) volume_visible = 0;   /* 7: stopping: the GUI stays */
            else if (gui_alpha(1, galpha, 1) != 0) {
                lg("VOLUME popup: could not restore projection alpha");
                volume_watch = 0;
            } else gui_changed = 1;   /* 7: a SIGTERM just now cleared it: the end puts the GUI back again */
            volume_visible = 0;
        }
        if (require_focus && (am_focus <= 0 || !dbus_connection_get_is_connected(am))) {
            lg("AM: music focus lost");
            err = 1;
            break;
        }
        r = read_full(fd, h, 4, 100);
        if (r < 0) continue;                    /* nothing yet: look at the bus again */
        if (r == 0) { lg("input ended"); break; }
        n = (uint32_t)h[0] << 24 | (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3];
        if (!n || n > sizeof au) { lg("bad access unit length %u", n); break; }
        if (read_full(fd, au, n, 5000) != 1) { lg("input ended inside an access unit"); break; }
        b = gst_buffer_new_and_alloc(n);
        memcpy(GST_BUFFER_DATA(b), au, n);
        if (pcm) {
            if (n % (2u * pcm_channels)) {
                lg("PCM chunk %u is not sample aligned", n);
                gst_buffer_unref(b);
                err = 1;
                break;
            }
            GST_BUFFER_TIMESTAMP(b) = (GstClockTime)bytes * GST_SECOND / pcm_bytes_per_second;
            GST_BUFFER_DURATION(b) = (GstClockTime)n * GST_SECOND / pcm_bytes_per_second;
        } else if (audio) {   /* AAC: 1024 samples a frame at 48 kHz */
            GST_BUFFER_TIMESTAMP(b) = (GstClockTime)frames * 1024 * GST_SECOND / 48000;
            GST_BUFFER_DURATION(b) = 1024 * GST_SECOND / 48000;
        } else {
            GST_BUFFER_TIMESTAMP(b) = (GstClockTime)frames * GST_SECOND / (fps > 0 ? fps : 30);
            GST_BUFFER_DURATION(b) = GST_SECOND / (fps > 0 ? fps : 30);
        }
        fr = gst_app_src_push_buffer(GST_APP_SRC(src), b);
        if (fr != GST_FLOW_OK) { lg("push: flow %d (%s)", fr, gst_flow_get_name(fr)); err = 1; break; }
        if (first < 0) { first = since(); lg("first %s pushed (%u bytes)", pcm ? "PCM chunk" : audio ? "AAC frame" : "access unit", n); }
        frames++; bytes += n;
        if (frames == 30 || frames % 300 == 0) lg("%lld %s pushed, %lld bytes", frames, pcm ? "PCM chunks" : audio ? "AAC frames" : "access units", bytes);
        if (file) usleep(pcm ? (useconds_t)((long long)n * 1000000 / pcm_bytes_per_second) : audio ? 21333 : (useconds_t)(1000000 / (fps > 0 ? fps : 30)));   /* a file plays at its own rate */
    }
    if (!err && !eos && !(stop_req && !audio)) {   /* 7: a stopped viewer does not wait for the last frames */
        double end = since() + 2;
        gst_app_src_end_of_stream(GST_APP_SRC(src));
        while (since() < end && !(stop_req && !audio)) {
            int r = drain_bus(bus, pipe);
            if (r == 1) { err = 1; break; }
            if (r == 2) break;
            usleep(50000);
        }
    }
    if (gui_changed) { gui_alpha(0, 255, 0); gui_changed = 0; }   /* the GUI back before the sink goes */
    gst_element_set_state(pipe, GST_STATE_NULL);
    drain_bus(bus, pipe);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    if (audio) {
        am_close();
        lg("RESULT %s: %lld %s, %lld bytes in %.1f s; focus %s (session %d, request %d%s%s)",
           err ? "GST_ERROR" : frames ? "PLAYED" : "NO_INPUT", frames, pcm ? "PCM chunks" : "AAC frames", bytes, first >= 0 ? since() - first : 0.0,
           !strcmp(am_stream, "-") ? "not asked" : am_stream, am_sid, am_req_code, am_notes[0] ? ", notify " : "", am_notes);
        if (logf_) fclose(logf_);
        return err ? 3 : frames ? 0 : 4;
    }
    fb_info("after");
    am_close();
    lg("RESULT %s: %lld access units, %lld bytes in %.1f s", err ? "GST_ERROR" : frames ? "SHOWN" : "NO_INPUT", frames, bytes,
       first >= 0 ? since() - first : 0.0);
    if (logf_) fclose(logf_);
    return err ? 3 : frames ? 0 : 4;
}
