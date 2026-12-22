/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * hicar-probe: answers one question on the car. Does a HarmonyOS 4 phone,
 * plugged into the CMU's USB port, run the HiCar wired control channel in
 * plaintext when the car declines encryption? If it does, the published
 * receivers' plaintext path can be ported without the unpublished vendor key
 * material.
 *
 *   1. wait for a Huawei (12d1) / Honor (339b) device in /sys/bus/usb/devices,
 *      logging every USB add/remove/change meanwhile (usbmgr may switch the
 *      phone to Android accessory mode, 18d1:2d0x: that is logged too)
 *   2. load the kernel's cdc_ncm module if it is not loaded (RAM only; it is
 *      unloaded again at the end if this program loaded it)
 *   3. listen on 0.0.0.0:<port>, send the 91-byte carInfo vendor request
 *   4. wait for the phone to come back as a CDC NCM network interface, give it
 *      <ip>/24
 *   5. accept the phone's control connection, send the connectId, answer the
 *      channel-management handshake declining encryption (TLV6 = 0), log every
 *      frame
 *   6. (probe 8) accept the socket request for business 19 (hicarAuth) on
 *      <auth_port>, take the phone's auth connection there and run HiChain in
 *      the car's role (hc_auth.c / hichain.c): first pairing hands the phone a
 *      fresh 6-digit PIN (also shown on the display) and swaps long-term keys,
 *      a paired phone is authenticated without a PIN. The pairing record (the
 *      unit's Ed25519 identity and the phones' public keys) is kept in the
 *      --state file on the stick.
 *   7. (probe 9) accept business 20 (DMSDP) on <dmsdp_port>: the 16-byte session
 *      negotiation names <dmsdp_control_port>, the phone connects there, the car
 *      sends OPTIONS, the phone switches the control connection to AES-128-CTR
 *      with the session key, then keep-alive, time sync and the device / service
 *      exchange (dmsdp.c). With display=1 the car declares an 800x480 display, and
 *      the phone answers with the port of its HiSight (screen projection) server,
 *      which this probe logs but does not connect to. Other socket requests are
 *      rejected.
 *
 * It writes only to its log, result and pairing files and the interface address.
 * It never touches usbmgr, devicemanager, sm.conf or /data_persist.
 *
 * Result codes (first word of the result file):
 *   DISPLAY_PORT      DMSDP encrypted, devices exchanged, the phone named its HiSight port
 *   DMSDP_OK          DMSDP encrypted and devices exchanged, no HiSight port (yet)
 *   DMSDP_FAILED      the DMSDP session ended in an error (see the text)
 *   DMSDP_NO_CONNECT  business 20 accepted, the phone did not connect (session or control)
 *   AUTH_OK           HiChain authentication succeeded (PIN pairing or reconnect)
 *   AUTH_FAILED       the auth connection ended in an error (see the text)
 *   AUTH_NO_CONNECT   business 19 accepted, the phone never opened the auth connection
 *   PLAINTEXT_OK      plaintext socket request for business 19 (pair=0 only)
 *   PHONE_ENCRYPTED   the phone sent encrypted frames although we declined
 *   PHONE_CLOSED      the phone closed the control connection after our answer
 *   NO_REQUEST        handshake answered, but no socket request in time
 *   NO_CONNECT        network up, the phone never connected
 *   NO_NCM            carInfo sent, the phone never became a network interface
 *   AOA               the phone went into Android accessory mode instead
 *   CARINFO_FAILED    the control transfer failed
 *   USB_DEBUG         the phone only showed up with USB debugging on (pid 5000)
 *   NO_DRIVER         cdc_ncm could not be loaded
 *   NO_PHONE          no Huawei / Honor device appeared
 *   ERROR             internal error (see log)
 *
 * Build: sh au/hicar/build.sh (host tests) / sh au/hicar/build.sh arm
 */
#define _GNU_SOURCE
#include "nearby.h"
#include "hc_auth.h"
#include "hc_crypto.h"
#include "dmsdp.h"
#include "nav517.h"
#include "hisight.h"
#include "mic.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <limits.h>
#include <linux/input.h>
#include <linux/usbdevice_fs.h>
#include <net/if.h>
#include <net/route.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERSION "hicar-probe 14.18"
#define MAX_DEV 32

/* ---- options ------------------------------------------------------------------ */
static struct {
    char sysfs[PATH_MAX], usbfs[PATH_MAX], cdc_ncm[PATH_MAX], usbnet[PATH_MAX];
    char model[16], bt[24], ip[20], log[PATH_MAX], result[PATH_MAX], say[PATH_MAX], carinfo_out[PATH_MAX];
    unsigned port;
    int wait_phone, wait_ncm, wait_connect, session, decline, no_usb, no_modules, fake_carinfo;
    /* probe 8: the auth connection */
    unsigned auth_port;
    int pair, auth_wait, after_auth;
    char auth_version[64], brand[64], state[PATH_MAX], pin[8];
    /* probe 9: DMSDP */
    unsigned dmsdp_port, dmsdp_cport;
    int dmsdp, display, width, height, dpi, fps, dmsdp_wait, after_dmsdp;
    char name[64], density[16];
    /* probe 9.1/9.2, tests: with --no-usb, the phone's interface (frame log, our address kept) */
    char iface[32];
    /* probe 9.3: seconds to wait for the phone's interface to go before unloading cdc_ncm;
     * tests: run only that wait (>= 0) and print what is still bound */
    int unload_wait, test_ncm_wait;
    /* probe 10: HiSight (screen projection): record the video to video_out */
    int hisight, hs_seconds, hs_bitrate, hs_max_mb, hs_wait;
    char video_out[PATH_MAX];
    /* 10.1: live view after the recording (hicar-view), and the phone's audio (logged only) */
    char view[PATH_MAX], view_log[PATH_MAX];
    int view_seconds, audio, audio_tcp, view_gui_alpha;
    unsigned audio_port;
    char audio_out[PATH_MAX];
    /* 11: the knob during the live view, as Android keys on the HiSight input connection */
    int keys, keys_grab, key_cw, key_ccw;
    /* 12.4: the unit's own buttons, as Android keys for the phone (the user: like CarPlay, HOME to
     * HiCar's home, music / navigation to HiCar's apps). HOME is code 102; music, navigation and
     * favourites are E / R / T (18-20), which is which is not known yet. 0 = not sent, -1 = leave
     * HiCar (12.3). The codes go in a BE16 field. */
    int key_home, key_e, key_r, key_t;
    char keys_dev[PATH_MAX];
    /* 12: the phone's audio played during the live view (hicar-view --audio), with focus */
    int audio_play;
    char audio_dev[160], audio_stream[96], audio_log[PATH_MAX];   /* 12.2: comma lists, paired */
    /* 12.1: ask for PCM (Codec 0) instead of AAC; keep recording the video during the live view */
    int audio_pcm, record_live;
    /* 12.2: the codecs asked for, in turn ("aac,pcm"): the next one after a data session that
     * brought nothing, or when the unit cannot play the current one */
    char audio_codecs[32];
    /* 12.5: more of the unit's keys on filtered-keyboard0 as Android keys, "linux:android,...":
     * run 031 showed the steering wheel's voice key as 34 (KEY_G) and its hang-up key as 45 (KEY_X);
     * 231 = VOICE_ASSIST, 6 = ENDCALL, 5 = CALL. A key listed here wins over the other settings. */
    char key_map[128];
    /* 12.6: the steering wheel's phone keys go by the phone's state (run 032: ENDCALL with no call turned
     * the phone's screen off, a long one opened its power menu; VOICE_ASSIST opened the phone's own
     * assistant chooser). Linux codes: answer 44 (KEY_Z), hang-up 45 (KEY_X), voice 34 (KEY_G).
     * key_answer: sent only while the phone rings (callState 1); key_hangup: sent only in a call or
     * while ringing; key_hangup_voice: sent instead while the assistant is on (voiceState != 0), e.g.
     * 4 BACK; an enabled voice button also uses key_hangup_voice while the assistant is active.
     * Otherwise it sends key_voice. 0 = not sent. key_map entries for these codes win. */
    int key_answer, key_hangup, key_hangup_voice, key_voice;
    /* 13: the car's microphone for the phone (mic1, needs audio=1: the phone's SETUP names our
     * audio port as server_port). mic_cmd prints S16LE 48 kHz mono on stdout, {dev} replaced by
     * the device; mic_device is a list: the next one when the capture ends or brings nothing
     * (and, for the next data session, when a whole session stayed silent). mic_out keeps the
     * first mic_out_seconds of what was sent (ADTS), for listening on a PC. */
    int mic, mic_bitrate, mic_out_seconds;
    char mic_cmd[200], mic_dev[96], mic_out[PATH_MAX], mic_log[PATH_MAX];
    /* 13.2: HiCar's navigation metadata (APK 14.2.0.400, MetaDataAbilityImpl / NavDataShareImpl): the car
     * asks on module 1 type 514 {"RequestAAData": nav_meta} (4 = navigation); the phone grants it
     * only to model ids in its NaviMetadataDevice list (built in: 0004CC06/07/08, 00049302/03/04;
     * hicar.conf model) and then sends type 527 records, kept one per line in nav_out. 0 = not asked. */
    int nav_meta, nav_hud;
    char nav_out[PATH_MAX];
    /* 13.2.1: run 037: with model 0004CC06 in carInfo the phone never went to its NCM network (it
     * did within a second with 00048000). The phone takes the car model for its lists from the
     * HiChain handshake (DeviceInfo CAR_MODE_ID), so auth_model goes there and into the DMSDP device
     * info (2003); carInfo and the deviceId (and so the pairing) keep model. Empty = model. */
    char auth_model[16];
    /* Resident: the car icon returns to Mazda. home_hold_ms only applies on the
     * native screen, to reopen projection. view_seconds 0 = unlimited. log_max_kb > 0:
     * the log starts over when it is that big (the resident log lives in RAM). */
    int home_hold_ms, log_max_kb;
    /* 14.2: voice_cmd 1: the wheel voice key sends HiCar its own voice command instead of key_voice: a
     * module 1 type 2 record (the phone's VoiceHotwordManager, data channel 2, APK 14.2.0.400)
     * {"intent":"startVoiceRecognize","wakeType":"buttonPress"} (PUSH_WAKE_UP), or stopVoiceRecognize
     * while the assistant is on (voiceState != 0); 14.7: wrapped in {"frontEndInfo":{...}} */
    int voice_cmd;
    /* 14.5: modem 1 (needs mic): phone calls over HiCar, the virtual modem (APK 14.2.0.400 ua/c): the
     * capability query on module 1 type 523 is answered "supported" and modemMic / modemSpeaker are
     * declared; the call's sound then comes as another stream to the audio port (played as the music
     * is) and the car's microphone goes up as for 小艺. 0 = the call stays on the phone / Bluetooth. */
    int modem;
    /* 14.7: button_port > 0: the HiCar button in the home screen (hicar-button.js, guimount.sh) asks
     * http://127.0.0.1:<port>/state.gif (200 while a HiCar picture is shown or hidden, else 404) and
     * /show.gif (HiCar shown again). 0 = no listener. */
    int button_port;
    /* 14.8: hot_keys 1: the unit's HOME (short), music (E) and navigation (R) buttons go to HiCar as its
     * own car keys instead of Android keys: module 1 type 509 {"KEYCODE":"HOME"|"MEDIA"|"NAVIGATION"}
     * (APK 14.2.0.400 HotKeyManager fb/b -> ACTION_DOCK_CLICK: as a tap on the dock's home / music /
     * navigation button: HOME on HiCar's home switches card page / icon page, MEDIA and NAVIGATION open
     * the last music / map app). Run 016: Android HOME (3) did nothing. The double HOME (14.6) is off then:
     * two HOME presses page the home screen. back_voice 1: BACK while 小艺 is on (voiceState != 0) sends
     * stopVoiceRecognize (as the voice key) instead of Android BACK, which did not close it. */
    int hot_keys, back_voice, volume_popup, split_audio;
    char music_gain_db[16];   /* 14.14: the music player's gain against CarPlay (hicar-view --gain-db), "" = none */
    /* 14.15: car run 047: the knob worked in Amap but not in Petal Maps. HiCar starts a projected app with
     * isNeedDefaultFocus / primaryInput / inputFeatures from the car info's PRIMARY_INPUT and
     * INPUT_FEATURES (APK 14.2.0.400 w5/b.s, CarKnobUtils.d: focus when PRIMARY_INPUT is 2 or 3, or
     * INPUT_FEATURES 2/4/6; INPUT_FEATURES "2" alone = knob-only unit, which turns touch features off).
     * We never sent them. input_features / primary_input (e.g. 3 = touch + knob, 2 = knob first) go
     * into the handshake's car info; empty = not sent. */
    char input_features[8], primary_input[8];
    /* 14.16: car run 18:27 and PC run 4 (12-17): after the projection starts the phone bonds over classic BT
     * to carInfo's bt; a made-up address fails and the phone shows "cannot communicate with the device".
     * bt = the unit's real address; identity_bt = the address the deviceId (the HiChain id, the phone's
     * trust record) is computed from, so a phone paired under the old address keeps its pairing.
     * Empty = bt. */
    char identity_bt[24];
} opt = {
    "/sys", "/dev/bus/usb", "/lib/modules/3.0.35/kernel/drivers/net/usb/cdc_ncm.ko",
    "/lib/modules/3.0.35/kernel/drivers/net/usb/usbnet.ko",
    "00048000", "06:C4:4D:41:5A:01", "192.168.66.150", "", "", "", "",
    32400, 300, 90, 30, 30, 1, 0, 0, 0,
    32401, 1, 90, 60, "A_0", "Mazda", "", "",
    32402, 32403, 1, 1, 800, 480, 160, 30, 30, 10, "Mazda", "1.0",
    "", 15, -1,
    1, 20, 2000000, 40, 30, "",
    "", "", 20, 1, 0, 0, 32404, "",
    1, 1, 22, 21, 3, 85, 3, 0, "/dev/input/filtered-keyboard0",
    1, "entertainmentMl", "MLENT", "",
    0, 0,
    "",
    "",
    5, 6, 4, 0,
    1, 64000, 120,
    "exec arecord -q -D {dev} -f S16_LE -r 48000 -c 1 -t raw", "mic,mic_hw", "", "",
    4, 0, "", "",
    0, 0, 1, 1, 0,
    0, 0, 0, 0,
    "",
    "", "",
    "",
};

static FILE *logf_;
static struct timespec t0;
static volatile sig_atomic_t stop_flag;

static double since(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - t0.tv_sec) + (double)(t.tv_nsec - t0.tv_nsec) / 1e9;
}

static void lg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void lg(const char *fmt, ...)
{
    va_list ap;
    FILE *f = logf_ ? logf_ : stderr;
    fprintf(f, "[%8.3f] ", since());
    va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fflush(f);
    /* The stick may be pulled before the end (2026-11-24 runs 003/004 lost their tail):
     * push the log to the FAT stick at least once a second. */
    if (logf_ && opt.log_max_kb > 0 && ftell(logf_) > (long)opt.log_max_kb * 1024 && opt.log[0]) {   /* 14 */
        FILE *nf = freopen(opt.log, "w", logf_);
        if (nf) { logf_ = nf; fprintf(logf_, "[%8.3f] (log started over at %d KB)\n", since(), opt.log_max_kb); }
        else logf_ = NULL;
    }
    if (logf_) {
        static double last_sync = -10;
        double now = since();
        if (now - last_sync >= 1.0) { fsync(fileno(logf_)); last_sync = now; }
    }
}

static void lg_hex(const char *what, const uint8_t *p, size_t n)
{
    char h[2 * 512 + 1];
    size_t show = n > 512 ? 512 : n;
    nb_hex(p, show, 0, h);
    lg("%s (%zu bytes): %s%s", what, n, h, show < n ? " ..." : "");
}

/* Text field with non-printable bytes escaped as \xNN. */
static void lg_text(const char *what, const uint8_t *p, size_t n)
{
    char t[4 * 256 + 1]; size_t i, o = 0;
    for (i = 0; i < n && i < 256; i++) {
        if (p[i] >= 0x20 && p[i] < 0x7f && p[i] != '\\') t[o++] = (char)p[i];
        else o += (size_t)sprintf(t + o, "\\x%02x", p[i]);
    }
    t[o] = 0;
    lg("%s (%zu bytes): \"%s\"%s", what, n, t, i < n ? " ..." : "");
}

/* Show a short note on the centre display through the stick's say.sh (detached): say.sh
 * shows the Chinese text when the dialog font shim works, otherwise the English one. */
static void say(const char *zh, const char *en)
{
    pid_t p;
    if (!opt.say[0]) return;
    p = fork();
    if (p == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); }
        execl("/bin/sh", "sh", opt.say, zh, en, (char *)NULL);
        _exit(127);
    }
}

static void finish(const char *code, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static char result_code[32] = "ERROR";
static char result_text[256] = "internal error";
static void finish(const char *code, const char *fmt, ...)
{
    va_list ap;
    snprintf(result_code, sizeof result_code, "%s", code);
    va_start(ap, fmt); vsnprintf(result_text, sizeof result_text, fmt, ap); va_end(ap);
}

/* ---- small file helpers ------------------------------------------------------------ */
static int read_line(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t n;
    if (!f) return -1;
    if (!fgets(out, (int)cap, f)) { fclose(f); return -1; }
    fclose(f);
    n = strlen(out);
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) out[--n] = 0;
    return 0;
}

static long read_num(const char *path, int base)
{
    char b[64];
    if (read_line(path, b, sizeof b)) return -1;
    return strtol(b, NULL, base);
}

/* ---- USB ---------------------------------------------------------------------------- */
typedef struct {
    char name[64];            /* sysfs device name, e.g. 1-1.1 */
    unsigned vid, pid, cls;
    long bus, dev;
    char mfr[64], prod[64];
} usbdev;

static int scan_usb(usbdev *d, int max)
{
    char dir[PATH_MAX], p[PATH_MAX + 64];
    DIR *dh; struct dirent *e; int n = 0;
    snprintf(dir, sizeof dir, "%s/bus/usb/devices", opt.sysfs);
    if (!(dh = opendir(dir))) return 0;
    while ((e = readdir(dh)) && n < max) {
        long v;
        if (e->d_name[0] == '.' || strchr(e->d_name, ':') || strncmp(e->d_name, "usb", 3) == 0) continue;
        snprintf(p, sizeof p, "%s/%s/idVendor", dir, e->d_name);
        if ((v = read_num(p, 16)) < 0) continue;
        memset(&d[n], 0, sizeof d[n]);
        snprintf(d[n].name, sizeof d[n].name, "%s", e->d_name);
        d[n].vid = (unsigned)v;
        snprintf(p, sizeof p, "%s/%s/idProduct", dir, e->d_name); d[n].pid = (unsigned)read_num(p, 16);
        snprintf(p, sizeof p, "%s/%s/bDeviceClass", dir, e->d_name); d[n].cls = (unsigned)read_num(p, 16);
        snprintf(p, sizeof p, "%s/%s/busnum", dir, e->d_name); d[n].bus = read_num(p, 10);
        snprintf(p, sizeof p, "%s/%s/devnum", dir, e->d_name); d[n].dev = read_num(p, 10);
        snprintf(p, sizeof p, "%s/%s/manufacturer", dir, e->d_name); read_line(p, d[n].mfr, sizeof d[n].mfr);
        snprintf(p, sizeof p, "%s/%s/product", dir, e->d_name); read_line(p, d[n].prod, sizeof d[n].prod);
        n++;
    }
    closedir(dh);
    return n;
}

static int is_phone(const usbdev *d) { return d->vid == 0x12d1 || d->vid == 0x339b; }
static int is_aoa(const usbdev *d) { return d->vid == 0x18d1 && d->pid >= 0x2d00 && d->pid <= 0x2d05; }

static const char *mode_of(const usbdev *d)
{
    if (!is_phone(d)) return is_aoa(d) ? "android-accessory" : "-";
    if (d->pid == 0x107d || d->pid == 0x107e || d->pid == 0x107f) return "normal";
    if (d->pid == 0x5000) return "usb-debugging(carInfo is ignored: switch USB debugging off)";
    return "unknown-pid";
}

/* Log the interfaces of device `name`; returns 1 if it has CDC NCM + CDC data. */
static int log_interfaces(const char *name)
{
    char dir[PATH_MAX], p[PATH_MAX + 64], link[PATH_MAX];
    DIR *dh; struct dirent *e; int ncm = 0, data = 0;
    size_t nl = strlen(name);
    snprintf(dir, sizeof dir, "%s/bus/usb/devices", opt.sysfs);
    if (!(dh = opendir(dir))) return 0;
    while ((e = readdir(dh))) {
        long c, s, pr; ssize_t k; const char *drv = "-";
        if (strncmp(e->d_name, name, nl) || e->d_name[nl] != ':') continue;
        snprintf(p, sizeof p, "%s/%s/bInterfaceClass", dir, e->d_name); c = read_num(p, 16);
        snprintf(p, sizeof p, "%s/%s/bInterfaceSubClass", dir, e->d_name); s = read_num(p, 16);
        snprintf(p, sizeof p, "%s/%s/bInterfaceProtocol", dir, e->d_name); pr = read_num(p, 16);
        snprintf(p, sizeof p, "%s/%s/driver", dir, e->d_name);
        k = readlink(p, link, sizeof link - 1);
        if (k > 0) { link[k] = 0; drv = strrchr(link, '/') ? strrchr(link, '/') + 1 : link; }
        lg("  interface %s class %02lx/%02lx/%02lx driver %s", e->d_name, c, s, pr, drv);
        if (c == 2 && s == 13) ncm = 1;
        if (c == 10) data = 1;
    }
    closedir(dh);
    return ncm && data;
}

static void log_dev(const char *what, const usbdev *d)
{
    lg("usb %s %s %04x:%04x class %02x bus %ld dev %ld \"%s\" \"%s\" mode %s", what, d->name, d->vid, d->pid,
       d->cls, d->bus, d->dev, d->mfr, d->prod, mode_of(d));
}

/* Rescan, log what changed since *prev, keep the new list in *prev. */
static void usb_diff(usbdev *prev, int *np)
{
    usbdev cur[MAX_DEV]; int n = scan_usb(cur, MAX_DEV), i, j;
    for (i = 0; i < n; i++) {
        for (j = 0; j < *np; j++) if (!strcmp(cur[i].name, prev[j].name)) break;
        if (j == *np) log_dev("add", &cur[i]);
        else if (cur[i].vid != prev[j].vid || cur[i].pid != prev[j].pid || cur[i].dev != prev[j].dev)
            log_dev("change", &cur[i]);
    }
    for (j = 0; j < *np; j++) {
        for (i = 0; i < n; i++) if (!strcmp(cur[i].name, prev[j].name)) break;
        if (i == n) log_dev("gone", &prev[j]);
    }
    memcpy(prev, cur, sizeof(usbdev) * (size_t)n);
    *np = n;
}

static int send_carinfo(const usbdev *d, const uint8_t *ci)
{
    char path[PATH_MAX];
    int fd, attempt, r = -1;
    if (opt.fake_carinfo) { lg("carInfo to %s: pretended (test mode)", d->name); return 0; }
    snprintf(path, sizeof path, "%s/%03ld/%03ld", opt.usbfs, d->bus, d->dev);
    fd = open(path, O_RDWR);
    if (fd < 0) {
        lg("open %s: %s", path, strerror(errno));
        snprintf(path, sizeof path, "/proc/bus/usb/%03ld/%03ld", d->bus, d->dev);
        fd = open(path, O_RDWR);
        if (fd < 0) { lg("open %s: %s", path, strerror(errno)); return -1; }
    }
    for (attempt = 1; attempt <= 3; attempt++) {
        uint8_t buf[NB_CARINFO_LEN];
        struct usbdevfs_ctrltransfer ct;
        memcpy(buf, ci, sizeof buf);
        memset(&ct, 0, sizeof ct);
        ct.bRequestType = NB_CARINFO_REQTYPE; ct.bRequest = NB_CARINFO_REQ;
        ct.wValue = NB_CARINFO_VALUE; ct.wIndex = NB_CARINFO_INDEX; ct.wLength = NB_CARINFO_LEN;
        ct.timeout = 1000; ct.data = buf;
        r = ioctl(fd, USBDEVFS_CONTROL, &ct);
        lg("carInfo attempt %d via %s: %d%s%s", attempt, path, r, r < 0 ? " " : "", r < 0 ? strerror(errno) : "");
        if (r == NB_CARINFO_LEN) break;
        usleep(300000);
    }
    close(fd);
    return r == NB_CARINFO_LEN ? 0 : -1;
}

/* ---- kernel modules (RAM only) ---------------------------------------------------- */
static int module_loaded(const char *name)
{
    char p[PATH_MAX]; struct stat st;
    snprintf(p, sizeof p, "%s/module/%s", opt.sysfs, name);
    return stat(p, &st) == 0;
}

static int insmod(const char *path)
{
    int fd = open(path, O_RDONLY); struct stat st; void *img; int r;
    if (fd < 0 || fstat(fd, &st)) { lg("insmod %s: %s", path, strerror(errno)); if (fd >= 0) close(fd); return -1; }
    img = malloc((size_t)st.st_size);
    if (!img || read(fd, img, (size_t)st.st_size) != st.st_size) { lg("insmod %s: read failed", path); free(img); close(fd); return -1; }
    close(fd);
    r = (int)syscall(SYS_init_module, img, (unsigned long)st.st_size, "");
    if (r) lg("insmod %s: %s", path, strerror(errno)); else lg("insmod %s: loaded", path);
    free(img);
    return r;
}

static int loaded_cdc_ncm;
static int ensure_cdc_ncm(void)
{
    if (module_loaded("cdc_ncm")) { lg("cdc_ncm already loaded"); return 0; }
    if (opt.no_modules) { lg("cdc_ncm not loaded and module loading is off"); return -1; }
    if (!module_loaded("usbnet") && insmod(opt.usbnet)) return -1;
    if (insmod(opt.cdc_ncm)) return -1;
    loaded_cdc_ncm = 1;
    return 0;
}

/* Push the log to the stick now (FAT: data, directory entry and FAT). */
static void lg_sync(void)
{
    if (logf_) { fflush(logf_); fsync(fileno(logf_)); }
}

/* USB interfaces bound to cdc_ncm (sysfs driver directory entries such as "1-1.1:1.0"). */
static int ncm_bound(char *names, size_t cap)
{
    char dir[PATH_MAX]; DIR *dh; struct dirent *e; int n = 0;
    if (names && cap) names[0] = 0;
    snprintf(dir, sizeof dir, "%s/bus/usb/drivers/cdc_ncm", opt.sysfs);
    if (!(dh = opendir(dir))) return 0;
    while ((e = readdir(dh))) {
        if (!strchr(e->d_name, ':') || e->d_name[0] == '.') continue;
        n++;
        if (names && strlen(names) + strlen(e->d_name) + 2 < cap) {
            if (names[0]) strcat(names, " ");
            strcat(names, e->d_name);
        }
    }
    closedir(dh);
    return n;
}

/* Wait up to secs for every cdc_ncm interface to go (the phone drops its USB network a few
 * seconds after the session ends); returns how many are still bound. */
static int ncm_wait_unbound(int secs)
{
    char names[256]; double t = since(), end = t + secs; int n = ncm_bound(names, sizeof names);
    if (!n) return 0;
    lg("cdc_ncm still bound to %s: waiting up to %d s for the phone to drop its USB network", names, secs);
    lg_sync();
    while (n && since() < end) { usleep(250000); n = ncm_bound(names, sizeof names); }
    if (n) lg("cdc_ncm still bound to %s after %.1f s", names, since() - t);
    else lg("the phone's USB network went away after %.1f s", since() - t);
    lg_sync();
    return n;
}

/* Car runs 015 / 016 (probe 9.2): with the phone still attached after a full DMSDP session,
 * rmmod cdc_ncm blocked 11 s and the unit restarted about a second after it returned. So the
 * module is only unloaded once nothing is bound to it; otherwise it stays (RAM only, gone at
 * the next start), as the unit's own drivers do. */
static void unload_cdc_ncm(void)
{
    double t;
    if (!loaded_cdc_ncm) return;
    if (ncm_wait_unbound(opt.unload_wait)) {
        lg("cdc_ncm left loaded: the phone's interface is still bound (unloading it then hung and the unit restarted, runs 015/016)");
        return;
    }
    t = since();
    if (syscall(SYS_delete_module, "cdc_ncm", O_NONBLOCK) == 0) lg("rmmod cdc_ncm: unloaded (%.1f s)", since() - t);
    else lg("rmmod cdc_ncm: %s (stays until the next restart)", strerror(errno));
    lg_sync();
}

/* ---- network interface ------------------------------------------------------------ */
/* Name of the network interface whose device is an interface of USB device `name`. */
static int find_netif(const char *name, char *ifname, size_t cap)
{
    char dir[PATH_MAX], p[PATH_MAX + 64], real[PATH_MAX];
    DIR *dh; struct dirent *e; size_t nl = strlen(name);
    snprintf(dir, sizeof dir, "%s/class/net", opt.sysfs);
    if (!(dh = opendir(dir))) return -1;
    while ((e = readdir(dh))) {
        const char *base;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s/device", dir, e->d_name);
        if (!realpath(p, real)) continue;
        base = strrchr(real, '/') ? strrchr(real, '/') + 1 : real;
        if (!strncmp(base, name, nl) && base[nl] == ':') {
            snprintf(ifname, cap, "%s", e->d_name);
            closedir(dh);
            return 0;
        }
    }
    closedir(dh);
    return -1;
}

#include "phone_addr.h"

static int set_addr(const char *ifname, const char *ip)
{
    struct ifreq r; struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    int s = socket(AF_INET, SOCK_DGRAM, 0), rc = -1;
    if (s < 0) return -1;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", ifname);
    a->sin_family = AF_INET;
    if (inet_pton(AF_INET, ip, &a->sin_addr) != 1) goto out;
    /* Run 027: a reconnect can leave our address on usb1:1 alongside DHCP.
     * Keep that lease and set the mask on the label holding our address. */
    if (phone_addr_present(s, &r)) {
        lg("reusing %s on %s", ip, r.ifr_name);
    } else if (ioctl(s, SIOCSIFADDR, &r)) {
        int err = errno;
        if (err != EEXIST || !phone_addr_present(s, &r)) {
            lg("SIOCSIFADDR %s: %s", ifname, strerror(err)); goto out;
        }
        lg("reusing %s on %s after EEXIST", ip, r.ifr_name);
    }
    inet_pton(AF_INET, "255.255.255.0", &a->sin_addr);
    if (ioctl(s, SIOCSIFNETMASK, &r)) { lg("SIOCSIFNETMASK %s: %s", ifname, strerror(errno)); goto out; }
    if (ioctl(s, SIOCGIFFLAGS, &r)) { lg("SIOCGIFFLAGS %s: %s", ifname, strerror(errno)); goto out; }
    r.ifr_flags |= IFF_UP | IFF_RUNNING;
    if (ioctl(s, SIOCSIFFLAGS, &r)) { lg("SIOCSIFFLAGS %s: %s", ifname, strerror(errno)); goto out; }
    lg("%s up with %s/24", ifname, ip);
    rc = 0;
out:
    close(s);
    return rc;
}

/* The unit runs udhcpc on every new usb* network interface (udev 99-usbdiscoverer.rules ->
 * /etc/udev/linux_dhcp_setup.sh), and the phone answers as a DHCP server: our address was
 * replaced by the phone's lease 2 s after we set it (car run 006), while the phone kept
 * connecting to the carInfo address. udhcpc is left alone; if our address is gone from the
 * interface, it is added back as the alias <if>:1, next to the leased one. */
static void ip4(const uint8_t *p, char *out);
/* The phone's network interface once it is configured: our address is kept on it for the
 * whole run. Car runs 013 / 014: the unit's udhcpc took a lease (192.168.66.223) right after
 * authentication and replaced 192.168.66.150; probe 9 only restored it before the control
 * connection, so the phone's next packets (its business-20 request) were dropped by the
 * kernel and the phone gave up about 8 s later. */
static char phone_if[IFNAMSIZ];

static void keep_addr(const char *ifname)
{
    struct ifreq r; struct in_addr cur;
    char alias[IFNAMSIZ], a[16]; int s, have;
    static char last_primary[16];
    if ((s = socket(AF_INET, SOCK_DGRAM, 0)) < 0) return;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", ifname);
    inet_pton(AF_INET, opt.ip, &((struct sockaddr_in *)&r.ifr_addr)->sin_addr);
    have = phone_addr_present(s, &r);
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", ifname);
    if (ioctl(s, SIOCGIFADDR, &r) == 0) {
        cur = ((struct sockaddr_in *)&r.ifr_addr)->sin_addr;
        ip4((const uint8_t *)&cur, a);
        if (strcmp(a, last_primary)) { lg("%s primary address now %s", ifname, a); snprintf(last_primary, sizeof last_primary, "%s", a); }
    }
    close(s);
    if (have) return;
    snprintf(alias, sizeof alias, "%s:1", ifname);
    if (set_addr(alias, opt.ip) == 0) lg("our %s was replaced (DHCP lease from the phone): added back as %s", opt.ip, alias);
}

/* ---- temporary firewall exception (probe 7, approved by the owner 2026-11-26) ---------
 * The unit's firewall (jci-fw.sh) has INPUT policy DROP and lets new TCP connections in only
 * on port 36000, which an OEM service already listens on (car run 008). While the phone's
 * USB network is up, one rule lets the phone reach the probe's own port on that interface
 * only:   iptables -I INPUT -i usbN -p tcp --dport <port> -j ACCEPT
 * It is deleted when the phone goes away and at the end of the run (also on SIGTERM); a
 * reboot rebuilds the whole firewall from jci-fw.sh in any case. Only usb1..usb99: usb0 is
 * the CarPlay gadget, and wlan0 / bluetooth are never touched. */
static char fw_cmd[PATH_MAX] = "/usr/sbin/iptables";
static int fw_enable = 1;
static char fw_if[IFNAMSIZ];          /* interface with our rule, "" when none */

/* Runs fw_cmd with args, logs its output; returns the exit status (-1: could not run). */
static int fw_run(const char *const *args)
{
    char *av[16]; int n = 0, pfd[2], st = -1; pid_t p; FILE *in; char line[256];
    void (*old)(int);
    av[n++] = fw_cmd;
    while (*args && n < 15) av[n++] = (char *)*args++;
    av[n] = NULL;
    if (pipe(pfd)) return -1;
    old = signal(SIGCHLD, SIG_DFL);   /* SIG_IGN would reap the child before waitpid */
    p = fork();
    if (p == 0) {
        int fd = open("/dev/null", O_RDONLY);
        if (fd >= 0) dup2(fd, 0);
        dup2(pfd[1], 1); dup2(pfd[1], 2); close(pfd[0]); close(pfd[1]);
        execv(fw_cmd, av);
        _exit(127);
    }
    close(pfd[1]);
    if (p > 0 && (in = fdopen(pfd[0], "r"))) {
        while (fgets(line, sizeof line, in)) { line[strcspn(line, "\n")] = 0; lg("  iptables: %s", line); }
        fclose(in);
    } else close(pfd[0]);
    if (p > 0 && waitpid(p, &st, 0) == p) st = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    else st = -1;
    signal(SIGCHLD, old);
    return st;
}

static int fw_ifname_ok(const char *ifname)
{
    const char *d = ifname + 3;
    if (strncmp(ifname, "usb", 3) || *d < '1' || *d > '9') return 0;
    while (*++d) if (*d < '0' || *d > '9' || d - ifname > 4) return 0;
    return 1;
}

/* The probe's ports: the control port, and (probe 8, pairing on) the auth port. */
static unsigned fw_port(int i)
{
    return i == 0 ? opt.port : i == 1 ? opt.auth_port : i == 2 ? opt.dmsdp_port : i == 3 ? opt.dmsdp_cport : opt.audio_port;
}
/* (10.1) the audio port twice: TCP (newer phones) and UDP (HiCar 14 and older) */
static const char *fw_proto(int i) { return i == 5 ? "udp" : "tcp"; }
static const char *fw_proto_uc(int i) { return i == 5 ? "UDP" : "TCP"; }
static int fw_nports(void) { return !opt.pair ? 1 : !opt.dmsdp ? 2 : !opt.audio ? 4 : 6; }

static void fw_rule(const char *op, const char *ifname, int i, const char **args)
{
    static char ps[8];
    snprintf(ps, sizeof ps, "%u", fw_port(i));
    args[0] = op; args[1] = "INPUT"; args[2] = "-i"; args[3] = ifname; args[4] = "-p"; args[5] = fw_proto(i);
    args[6] = "--dport"; args[7] = ps; args[8] = "-j"; args[9] = "ACCEPT"; args[10] = NULL;
}

static void fw_close(void)
{
    const char *a[11]; int i;
    if (!fw_if[0]) return;
    for (i = 0; i < fw_nports(); i++) {
        int k = 0;
        fw_rule("-D", fw_if, i, a);
        /* one per -D; more than one only if an earlier run was killed before it cleaned up */
        while (k < 8 && fw_run(a) == 0) k++;
        lg("firewall: removed %d rule(s) for %s %u on %s%s", k, fw_proto_uc(i), fw_port(i), fw_if, k ? "" : " (none found!)");
    }
    fw_if[0] = 0;
}

static void fw_open(const char *ifname)
{
    const char *a[11]; int rc, i, added = 0;
    if (!fw_enable || !strcmp(fw_if, ifname)) return;
    fw_close();                                   /* the phone came back on another interface */
    if (!fw_ifname_ok(ifname)) { lg("firewall: %s is not a usb1..usb99 interface, left alone", ifname); return; }
    for (i = 0; i < fw_nports(); i++) {
        fw_rule("-I", ifname, i, a);
        rc = fw_run(a);
        if (rc != 0) { lg("firewall: adding the rule for %s %u on %s failed (exit %d)", fw_proto_uc(i), fw_port(i), ifname, rc); continue; }
        added++;
        lg("firewall: %s %u let in on %s only, until the phone goes away or the probe ends", fw_proto_uc(i), fw_port(i), ifname);
    }
    if (!added) return;
    snprintf(fw_if, sizeof fw_if, "%s", ifname);
    {
        const char *l[] = { "-L", "INPUT", "-n", "-v", NULL };
        fw_run(l);
    }
}

/* ---- control channel ---------------------------------------------------------------- */
static int write_all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t k = send(fd, p, n, MSG_NOSIGNAL);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        p += k; n -= (size_t)k;
    }
    return 0;
}

static int send_frame(int fd, uint32_t type, const uint8_t *payload, size_t n)
{
    static uint8_t out[NB_MAX_PAYLOAD + 32];
    size_t k = nb_frame_encode(type, payload, n, out, sizeof out);
    if (!k) return -1;
    lg_hex("tx frame", out, k);
    return write_all(fd, out, k);
}

typedef struct {
    int handshake, encrypted_rx, plaintext_auth, requests, closed;
    long enc_request;
    /* probe 8 */
    int auth_offered, auth_conns, auth_status, auth_mode, dmsdp_requests, other_requests, pin_said;
    char auth_fail[200], phone_version[64];
    /* probe 9 */
    int dmsdp_offered, dm_conns, dmc_conns, display_said;
    /* probe 9.1 */
    int ctl_conns;
} sess_state;

/* ---- HiCar auth connection (probe 8) --------------------------------------------------
 * Random bytes for HiChain and the PIN come from /dev/urandom. The pairing record lives in
 * opt.state on the stick (written atomically: temporary file, fsync, rename). */
static hc_trust trust;
static ha_session auth;
static int auth_fd = -1, auth_ls = -1;
static char self_id[65], phone_ip[16] = "0.0.0.0";

static int urandom_fn(void *ctx, uint8_t *out, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY); size_t got = 0;
    (void)ctx;
    if (fd < 0) return -1;
    while (got < n) {
        ssize_t k = read(fd, out + got, n - got);
        if (k <= 0) { if (k < 0 && errno == EINTR) continue; close(fd); return -1; }
        got += (size_t)k;
    }
    close(fd);
    return 0;
}

static void make_pin(char pin[7])
{
    uint32_t v;
    if (opt.pin[0]) { snprintf(pin, 7, "%s", opt.pin); return; }   /* offline tests only */
    do { if (urandom_fn(NULL, (uint8_t *)&v, sizeof v)) v = (uint32_t)time(NULL); } while (v >= 4294000000u);
    snprintf(pin, 7, "%06u", (unsigned)(v % 1000000u));
}

static void trust_load(void)
{
    char buf[4096]; size_t n = 0; FILE *f;
    memset(&trust, 0, sizeof trust);
    if (!opt.state[0]) { lg("pairing record: none kept (no --state), this run pairs in memory only"); return; }
    if (!(f = fopen(opt.state, "r"))) { lg("pairing record %s: none yet (%s)", opt.state, strerror(errno)); return; }
    n = fread(buf, 1, sizeof buf - 1, f); fclose(f);
    if (hc_trust_parse(buf, n, &trust)) {
        char bad[PATH_MAX + 8];
        snprintf(bad, sizeof bad, "%s.bad", opt.state);
        rename(opt.state, bad);
        memset(&trust, 0, sizeof trust);
        lg("pairing record %s unreadable: moved to %s, starting a new one", opt.state, bad);
    } else {
        lg("pairing record: unit identity %s, %d paired phone(s)", trust.have_seed ? "present" : "not yet created", trust.npeers);
    }
    hc_wipe(buf, sizeof buf);
}

static void trust_save(void)
{
    char buf[4096], tmp[PATH_MAX + 8]; size_t n; int fd; int ok = 0;
    if (!opt.state[0]) return;
    n = hc_trust_format(&trust, buf, sizeof buf);
    snprintf(tmp, sizeof tmp, "%s.tmp", opt.state);
    fd = n ? open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600) : -1;
    if (fd >= 0) {
        size_t w = 0;
        while (w < n) {
            ssize_t k = write(fd, buf + w, n - w);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) break;
            w += (size_t)k;
        }
        ok = w == n && fsync(fd) == 0;
        close(fd);
        ok = ok && rename(tmp, opt.state) == 0;
        if (!ok) unlink(tmp);
    }
    hc_wipe(buf, sizeof buf);
    sync();
    if (ok) lg("pairing record saved to %s (%d paired phone(s))", opt.state, trust.npeers);
    else lg("pairing record could NOT be saved to %s: %s (the next run will ask for a PIN again)", opt.state, strerror(errno));
}

static void auth_send(void *ctx, const char *b, size_t n)
{
    (void)ctx;
    /* the handshake answer carries the PIN: the log gets lengths only for what we send */
    lg("auth tx %zu bytes", n);
    if (auth_fd >= 0 && write_all(auth_fd, (const uint8_t *)b, n)) lg("auth send: %s", strerror(errno));
}

static void auth_note(void *ctx, const char *t) { (void)ctx; lg("auth: %s", t); }

static void auth_close(sess_state *st, const char *why)
{
    if (auth_fd < 0) return;
    close(auth_fd); auth_fd = -1;
    if (st->auth_status == 0) {
        st->auth_status = -1;
        snprintf(st->auth_fail, sizeof st->auth_fail, "%s (after %d handshake(s), HiChain %s)", why,
                 auth.handshakes, auth.hichain_seen ? "started" : "not started");
    }
    lg("auth connection closed: %s", why);
}

static void auth_accept(sess_state *st)
{
    struct sockaddr_in peer; socklen_t pl = sizeof peer; char ip[32], pin[7]; int fd;
    fd = accept(auth_ls, (struct sockaddr *)&peer, &pl);
    if (fd < 0) return;
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
    if (auth_fd >= 0 || st->auth_status) {
        lg("another auth connection from %s:%u refused (one per run)", ip, ntohs(peer.sin_port));
        close(fd);
        return;
    }
    lg("phone opened the auth connection from %s:%u", ip, ntohs(peer.sin_port));
    snprintf(phone_ip, sizeof phone_ip, "%s", ip);
    st->auth_conns++;
    make_pin(pin);
    if (ha_init(&auth, self_id, opt.auth_version, opt.auth_model[0] ? opt.auth_model : opt.model, opt.brand, pin, &trust, urandom_fn, NULL) ||
        (opt.input_features[0] && ha_add_info(&auth, "INPUT_FEATURES", opt.input_features)) ||
        (opt.primary_input[0] && ha_add_info(&auth, "PRIMARY_INPUT", opt.primary_input))) {
        lg("auth session could not be set up");
        close(fd);
        return;
    }
    hc_wipe(pin, sizeof pin);
    auth_fd = fd;
}

/* Data on the auth connection. */
static void auth_read(sess_state *st, double *stop_at)
{
    static uint8_t buf[8192]; char t[2 * 1024]; ssize_t k; int s, i, o = 0;
    ha_io io = { auth_send, auth_note, NULL };
    k = recv(auth_fd, buf, sizeof buf, 0);
    if (k == 0) { auth_close(st, "the phone closed the auth connection"); return; }
    if (k < 0) { if (errno != EINTR) auth_close(st, strerror(errno)); return; }
    /* what the phone sends holds no secret (public values, ciphertext): log it as text */
    for (i = 0; i < k && o < (int)sizeof t - 5; i++)
        o += (buf[i] >= 0x20 && buf[i] < 0x7f) ? (t[o] = (char)buf[i], 1) : sprintf(t + o, "\\x%02x", buf[i]);
    t[o] = 0;
    lg("auth rx %zd bytes: %s%s", k, t, i < k ? " ..." : "");
    s = ha_feed(&auth, buf, (size_t)k, &io);
    if (auth.trust_changed) { auth.trust_changed = 0; trust_save(); }
    if (auth.mode == HA_MODE_PIN && !st->pin_said) {
        char zh[96], en[96];
        st->pin_said = 1;
        snprintf(zh, sizeof zh, "连接码 %s\n手机上如要求输入，请输入此码", auth.pin);
        snprintf(en, sizeof en, "PIN %s\nEnter it on the phone if it asks", auth.pin);
        say(zh, en);
    }
    snprintf(st->phone_version, sizeof st->phone_version, "%s", auth.phone_version);
    if (s == HA_SUCCEEDED && st->auth_status == 0) {
        st->auth_status = 1; st->auth_mode = auth.mode;
        lg("AUTHENTICATED: %s; watching the control channel %d s for what the phone asks next",
           auth.mode == HA_MODE_PIN ? "first pairing with the PIN" : "trusted reconnect", opt.after_auth);
        if (opt.dmsdp) say("HiCar 认证成功\n手机上如有提示，请点允许", "HiCar authentication OK\nAccept any prompt on the phone");
        else say("HiCar 认证成功\n（本测试到此为止）", "HiCar authentication OK\n(this test stops here)");
        *stop_at = since() + opt.after_auth;
    } else if (s == HA_FAILED && st->auth_status == 0) {
        st->auth_status = -1;
        snprintf(st->auth_fail, sizeof st->auth_fail, "%s", auth.fail);
        close(auth_fd); auth_fd = -1;
        *stop_at = since() + 3;
    }
}

/* ---- DMSDP (probe 9) --------------------------------------------------------------------
 * business 20 on opt.dmsdp_port, its control connection on opt.dmsdp_cport (both listeners
 * open from the start, both let in on usbN only). dmsdp.c does the protocol. */
static dm_session dm;
static int dm_on, dm_fd = -1, dm_ls = -1, dmc_fd = -1, dmc_ls = -1;

static long long now_ms(void) { return (long long)(since() * 1000.0); }

static void dm_send_cb(void *ctx, int ch, const uint8_t *b, size_t n)
{
    int fd = ch == DM_CH_SESSION ? dm_fd : dmc_fd;
    (void)ctx;
    lg("dmsdp tx %s %zu bytes", ch == DM_CH_SESSION ? "business-20" : "control", n);
    if (fd >= 0 && write_all(fd, b, n)) lg("dmsdp send: %s", strerror(errno));
}

static void dm_note_cb(void *ctx, const char *t) { (void)ctx; lg("dmsdp: %s", t); }

static int ac_pcm_now(void);   /* 12.2: the codec the next audio SETUP asks for */
static void au_tick(void);
static void dm_audio_cb(void *ctx, int event) { (void)ctx; (void)event; au_tick(); }   /* 12.2: before the SETUP goes out */
static void dm_mic_cb(void *ctx, int event, unsigned port);   /* 13 */

/* 13.2: every navigation metadata record, one JSON per line (the turn image inside it too) */
static FILE *nav_file; static long long nav_bytes;
static void dm_nav_cb(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    if (!opt.nav_out[0] || nav_bytes > (8LL << 20)) return;   /* 8 MB at most */
    if (!nav_file && !(nav_file = fopen(opt.nav_out, "a"))) { lg("NAV: %s: %s", opt.nav_out, strerror(errno)); opt.nav_out[0] = 0; return; }
    fprintf(nav_file, "%.3f ", since()); fwrite(p, 1, n, nav_file); fputc('\n', nav_file); fflush(nav_file);
    nav_bytes += (long long)n;
}

static void dm_start(void)
{
    dm_config c; dm_io io = { dm_send_cb, dm_note_cb, NULL, dm_audio_cb, dm_mic_cb, dm_nav_cb };
    memset(&c, 0, sizeof c);
    snprintf(c.self_id, sizeof c.self_id, "%s", self_id);
    snprintf(c.name, sizeof c.name, "%s", opt.name);
    snprintf(c.bt, sizeof c.bt, "%s", opt.bt);
    snprintf(c.local_ip, sizeof c.local_ip, "%s", opt.ip);
    snprintf(c.phone_ip, sizeof c.phone_ip, "%s", phone_ip);
    snprintf(c.model, sizeof c.model, "%s", opt.auth_model[0] ? opt.auth_model : opt.model);   /* 13.2.1 */
    c.display = opt.display; c.width = c.video_w = opt.width; c.height = c.video_h = opt.height;
    c.dpi = opt.dpi; c.fps = opt.fps; c.codec = 1;
    snprintf(c.density, sizeof c.density, "%s", opt.density);
    c.udp_ka = 0; c.ka_retry = 160; c.platform = 0;
    c.speaker = opt.audio; c.audio_port = opt.audio_port; c.audio_pcm = ac_pcm_now();   /* 12.1, 12.2 */
    c.mic = opt.mic && opt.audio;   /* 13: sent from the audio port, which the phone's SETUP names */
    c.modem = opt.modem;            /* 14.5: calls over HiCar (needs c.mic) */
    c.nav_mask = opt.nav_meta;      /* 13.2 */
    /* HiCar 14 and older send their audio over UDP (OpenHC: they do not take the TCP way) */
    c.audio_udp = !opt.audio_tcp && atoi(auth.phone_version) > 0 && atoi(auth.phone_version) < 15;
    {
        size_t i; for (i = 0; c.bt[i]; i++) if (c.bt[i] >= 'a' && c.bt[i] <= 'f') c.bt[i] = (char)(c.bt[i] - 32);
    }
    if (dm_init(&dm, &c, auth.key, opt.dmsdp_cport, urandom_fn, NULL, &io) == 0) {
        dm_on = 1;
        lg("DMSDP session set up (display %s, phone %s)", opt.display ? "declared" : "not declared", phone_ip);
    }
}

static int accept_one(int ls, const char *what)
{
    struct sockaddr_in peer; socklen_t pl = sizeof peer; char ip[32]; int fd = accept(ls, (struct sockaddr *)&peer, &pl);
    if (fd < 0) return -1;
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
    lg("phone opened the %s connection from %s:%u", what, ip, ntohs(peer.sin_port));
    return fd;
}

/* ---- HiSight (probe 10) ------------------------------------------------------------------
 * The phone named its projection port in DMSDP (module 5). The car connects to it (bound to
 * our 192.168.66.150), negotiates (hisight.c: plaintext ANNOUNCE, then AES-CTR with the session
 * key), connects to the video port the SETUP answer names, sends PLAY and writes the decrypted
 * H.264 access units (Annex-B) to the stick for opt.hs_seconds after the first frame; then
 * TEARDOWN. Nothing is shown on the screen yet, and no touch / key input is declared. */
static hs_session hs;
static hs_video hv;
static int hs_on, hs_fd = -1, hv_fd = -1, hr_fd = -1, hs_want_video, hs_want_remote, hs_connect_failed;
static int hs_play_ok, hs_end_reason, hs_w, hs_h, hs_fps, hs_full;
static double hs_first_frame, hs_last_frame, hs_stop_rec, hs_last_vsync;
static FILE *hs_file;
static long long hs_bytes_out, hs_keyframes, hs_sps, hs_pps, hs_gap_frames;
static char hs_fail[240];

static const char *hs_reason(int r)
{
    switch (r) {
    case HS_END_CONTROL_CLOSED: return "the phone closed the control connection";
    case HS_END_VIDEO_CLOSED: return "the phone closed the video connection";
    case HS_END_REMOTE_CLOSED: return "the input connection closed";
    case HS_END_LOCAL_SHUTDOWN: return "ended by the probe";
    case HS_END_PEER_TEARDOWN: return "the phone sent TEARDOWN";
    }
    return "?";
}

/* TCP to the phone, from our own address (the phone saw it authenticate), within ms. */
static int connect_phone(const char *ip, int port, int ms, char *why, size_t cap)
{
    struct sockaddr_in a, me; int fd = socket(AF_INET, SOCK_STREAM, 0), fl, e = 0, one = 1; socklen_t el = sizeof e;
    struct pollfd q;
    if (fd < 0) { snprintf(why, cap, "socket: %s", strerror(errno)); return -1; }
    memset(&me, 0, sizeof me); me.sin_family = AF_INET; inet_pton(AF_INET, opt.ip, &me.sin_addr);
    if (bind(fd, (struct sockaddr *)&me, sizeof me)) lg("hisight: cannot bind to %s (%s), the system picks the source", opt.ip, strerror(errno));
    memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) { snprintf(why, cap, "bad address %s", ip); close(fd); return -1; }
    fl = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS) {
        snprintf(why, cap, "connect: %s", strerror(errno)); close(fd); return -1;
    }
    q.fd = fd; q.events = POLLOUT; q.revents = 0;
    if (poll(&q, 1, ms) <= 0) { snprintf(why, cap, "no answer in %d ms", ms); close(fd); return -1; }
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) || e) { snprintf(why, cap, "connect: %s", strerror(e ? e : errno)); close(fd); return -1; }
    fcntl(fd, F_SETFL, fl);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

/* ---- 10.1: live view (hicar-view, a child process fed through a pipe) ------------------
 * After the recording the access units go to hicar-view (BE32 length || unit) for
 * opt.view_seconds, starting at a key frame. The pipe is non-blocking: a unit that does not fit
 * is dropped and the feed waits for the next key frame. The viewer's own log has its result. */
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#define F_GETPIPE_SZ 1032
#endif
/* 14.1: view_seconds 0 (resident: until the phone goes) must not reach the viewer or the player as
 * "--seconds 0": hicar-view takes that literally and ends at the first frame, the probe then tears
 * the projection down (car, 2026-12-08: HiCar dropped as soon as it connected, again and again).
 * They get about three years instead; the probe ends them itself when the phone goes. */
#define VIEW_FOREVER_S 100000000
static int child_seconds(int extra)
{
    return opt.view_seconds > 0 ? opt.view_seconds + extra : VIEW_FOREVER_S;
}
static pid_t view_pid = -1;
static int view_fd = -1, view_wait_key = 1, view_tried, view_cap;
static int view_hidden; static long long view_hides;   /* 14: HiCar hidden by the car icon, the session goes on */
static int rtc_seen;   /* 14.2: dm.return_to_car already acted on */
static void view_hide(const char *why); static void view_show(const char *why);
static long long view_frames, view_drops, view_skipped;
static double view_until;
static char view_result[200];

static int view_start(int w, int h, int fps)
{
    int pfd[2]; pid_t pid; char ws[12], hs[12], fs[12], ss[12], as[12];
    if (pipe(pfd)) { lg("view: pipe: %s", strerror(errno)); return -1; }
    if (fcntl(pfd[1], F_SETPIPE_SZ, 1 << 20) < 0) lg("view: pipe size: %s", strerror(errno));
    view_cap = fcntl(pfd[1], F_GETPIPE_SZ);
    if (view_cap <= 0) view_cap = 65536;
    snprintf(ws, sizeof ws, "%d", w); snprintf(hs, sizeof hs, "%d", h); snprintf(fs, sizeof fs, "%d", fps);
    snprintf(ss, sizeof ss, "%d", child_seconds(0));
    snprintf(as, sizeof as, "%d", opt.view_gui_alpha);
    pid = fork();
    if (pid == 0) {
        int fd;
        dup2(pfd[0], 0);
        for (fd = 3; fd < 1024; fd++) close(fd);   /* no socket of ours may outlive us in the viewer */
        const char *args[15] = {opt.view, "--seconds", ss, "--width", ws, "--height", hs, "--fps", fs, "--gui-alpha", as};
        int n = 11;
        if (opt.volume_popup) args[n++] = "--volume-popup";
        if (opt.view_log[0]) { args[n++] = "--log"; args[n++] = opt.view_log; }
        args[n] = NULL;
        execv(opt.view, (char *const *)args);
        _exit(127);
    }
    close(pfd[0]);
    if (pid < 0) { close(pfd[1]); lg("view: fork: %s", strerror(errno)); return -1; }
    fcntl(pfd[1], F_SETFL, fcntl(pfd[1], F_GETFL, 0) | O_NONBLOCK);
    view_fd = pfd[1]; view_pid = pid; view_wait_key = 1;
    lg("VIEW: live view started (%s, pid %d, pipe %d bytes) for %d s", opt.view, (int)pid, view_cap, opt.view_seconds);
    return 0;
}

static void view_feed(const hs_frame *f, int key)
{
    uint8_t h[4]; int queued = 0; struct iovec v[2]; ssize_t k;
    if (view_fd < 0) return;
    if (view_wait_key && !key) { view_skipped++; return; }
    view_wait_key = 0;
    if (ioctl(view_fd, FIONREAD, &queued) < 0) queued = 0;
    if ((long long)queued + 4 + (long long)f->len > view_cap) { view_drops++; view_wait_key = 1; return; }
    h[0] = (uint8_t)(f->len >> 24); h[1] = (uint8_t)(f->len >> 16); h[2] = (uint8_t)(f->len >> 8); h[3] = (uint8_t)f->len;
    v[0].iov_base = h; v[0].iov_len = 4; v[1].iov_base = (void *)f->es; v[1].iov_len = f->len;
    k = writev(view_fd, v, 2);
    if (k != (ssize_t)(4 + f->len)) {
        lg("view: the viewer stopped taking frames (%s)", k < 0 ? strerror(errno) : "short write");
        close(view_fd); view_fd = -1;
        return;
    }
    view_frames++;
}

/* ---- 11: the knob during the live view -------------------------------------------------
 * The unit's GUI reads the commander from /dev/input/filtered-keyboard0 as a keyboard
 * (jci/gui/common/js/Multicontroller.js): Enter = pressed, arrows = tilted, Backspace = BACK
 * button, M = turned clockwise, N = turned counter-clockwise. While the projection is shown the
 * device is grabbed (EVIOCGRAB, so the hidden GUI does not act on the knob; the kernel lets go when
 * the descriptor is closed, also if the probe dies) and each key goes to the phone as an Android key
 * event on the HiSight input connection. Every key event is logged, mapped or not. */
static int kb_fd = -1, kb_grabbed;
static long long kb_events, kb_sent, kb_unmapped, kb_failed, kb_exit;

/* 12.5: key_map, "linux:android,..." (parsed once) */
static int km_n = -1, km_from[16], km_to[16];
static int key_map_find(int code)
{
    int i;
    if (km_n < 0) {
        const char *p = opt.key_map;
        km_n = 0;
        while (*p && km_n < 16) {
            char *e; long a = strtol(p, &e, 10), b;
            if (e == p || *e != ':') break;
            b = strtol(e + 1, &e, 10);
            if (a > 0 && a < 1024 && b > 0 && b < 65536) { km_from[km_n] = (int)a; km_to[km_n] = (int)b; km_n++; }
            p = e;
            while (*p == ',' || *p == ' ') p++;
        }
    }
    for (i = 0; i < km_n; i++) if (km_from[i] == code) return km_to[i];
    return 0;
}

/* 12.6: the steering wheel's phone keys, decided on the press by the phone's state; 0 = not sent */
static int wheel_key(int code, const char **why)
{
    int call = dm_on ? dm.call_state : 0, voice = dm_on ? dm.voice_state : 0;
    if (code == KEY_Z) {
        *why = call == 1 ? "the phone rings: answer" : "no incoming call";
        return call == 1 ? opt.key_answer : 0;
    }
    if (code == KEY_X) {
        if (call) { *why = call == 1 ? "the phone rings: reject" : "in a call: hang up"; return opt.key_hangup; }
        if (voice) { *why = "the assistant is on: close it"; return opt.key_hangup_voice; }
        *why = "no call, no assistant";
        return 0;
    }
    if (code == KEY_G) {
        if (voice && opt.key_voice) {
            *why = "the assistant is on: close it";
            return opt.key_hangup_voice;
        }
        *why = opt.key_voice ? "voice key" : "voice key not sent (12.6)";
        return opt.key_voice;
    }
    return -1;
}

static int knob_android(int code)
{
    int m = key_map_find(code);
    if (m > 0) return m;
    switch (code) {
    case KEY_ENTER: return 23;                       /* DPAD_CENTER */
    case KEY_UP: return 19;                          /* DPAD_UP */
    case KEY_DOWN: return 20;                        /* DPAD_DOWN */
    case KEY_LEFT: return 21;                        /* DPAD_LEFT */
    case KEY_RIGHT: return 22;                       /* DPAD_RIGHT */
    case KEY_BACKSPACE: return 4;                    /* BACK */
    case KEY_M: return opt.key_cw;                   /* turned clockwise (hicar.conf key_cw) */
    case KEY_N: return opt.key_ccw;                  /* turned counter-clockwise (key_ccw) */
    /* 12.4: the unit's buttons (key_home, key_e, key_r, key_t): > 0 that Android key; 0 not mapped
     * (-1 here); -1 leave HiCar (-2 here) */
    case KEY_HOME: return opt.key_home > 0 ? opt.key_home : opt.key_home < 0 ? -2 : -1;
    case KEY_E: return opt.key_e > 0 ? opt.key_e : opt.key_e < 0 ? -2 : -1;
    case KEY_R: return opt.key_r > 0 ? opt.key_r : opt.key_r < 0 ? -2 : -1;
    case KEY_T: return opt.key_t > 0 ? opt.key_t : opt.key_t < 0 ? -2 : -1;
    }
    return -1;
}

static const char *knob_name(int code)
{
    switch (code) {
    case KEY_ENTER: return "press"; case KEY_UP: return "tilt up"; case KEY_DOWN: return "tilt down";
    case KEY_LEFT: return "tilt left"; case KEY_RIGHT: return "tilt right"; case KEY_BACKSPACE: return "back";
    case KEY_M: return "turn cw"; case KEY_N: return "turn ccw";
    case KEY_HOME: return "home"; case KEY_E: return "music (E)"; case KEY_R: return "navigation (R)"; case KEY_T: return "favourites (T)";
    case KEY_G: return "wheel voice"; case KEY_X: return "wheel hang-up"; case KEY_Z: return "wheel answer";
    }
    return "key";
}

static void knob_close(void)
{
    if (kb_fd < 0) return;
    if (kb_grabbed) ioctl(kb_fd, EVIOCGRAB, 0);
    close(kb_fd); kb_fd = -1; kb_grabbed = 0;
    lg("KEYS: knob given back to the unit: %lld key event(s), %lld sent to the phone, %lld not mapped, %lld failed",
       kb_events, kb_sent, kb_unmapped, kb_failed);
}

static void knob_open(void)
{
    if (!opt.keys || kb_fd >= 0) return;
    if (hr_fd < 0) { lg("KEYS: no input connection to the phone, the knob is not used"); return; }
    if ((kb_fd = open(opt.keys_dev, O_RDONLY | O_NONBLOCK)) < 0) { lg("KEYS: %s: %s", opt.keys_dev, strerror(errno)); return; }
    if (opt.keys_grab) {
        if (ioctl(kb_fd, EVIOCGRAB, 1) == 0) kb_grabbed = 1;
        else lg("KEYS: grab: %s (the unit's GUI sees the knob too)", strerror(errno));
    }
    lg("KEYS: knob on %s%s; cw -> %d, ccw -> %d, press 23, tilts 19-22, back 4", opt.keys_dev,
       kb_grabbed ? " (grabbed)" : "", opt.key_cw, opt.key_ccw);
}

static void knob_send(int down, int code)
{
    uint8_t iv[16], pkt[HS_KEY_PACKET];
    if (hr_fd < 0) { kb_failed++; return; }
    if (urandom_fn(NULL, iv, sizeof iv) || hs_uibc_key(auth.key, iv, down, code, 0, pkt) != HS_KEY_PACKET ||
        write_all(hr_fd, pkt, sizeof pkt)) {
        kb_failed++; lg("KEYS: sending key %d %s failed: %s", code, down ? "down" : "up", strerror(errno));
        return;
    }
    kb_sent++;
}

/* 14: hidden: the knob is read without the grab, only for the next long HOME */
static void knob_watch(void)
{
    if (!opt.keys || kb_fd >= 0) return;
    if ((kb_fd = open(opt.keys_dev, O_RDONLY | O_NONBLOCK)) < 0) { lg("KEYS: %s: %s", opt.keys_dev, strerror(errno)); return; }
    kb_grabbed = 0;
    lg("KEYS: watching %s for a long HOME (not grabbed: the unit has the knob)", opt.keys_dev);
}

static int ap_can_switch(void);   /* 12.2: a long BACK switches the sound output */
static void ap_switch_out(void);
static double kb_back_down, kb_home_down, kb_home_last_up;   /* 14.6: last short HOME release */
static long long kb_hidden_logged;   /* 14.6: keys logged while hidden */

/* 14.2 / 14.7: HiCar's own voice command (module 1 type 2), as the wheel voice key sends it */
static int voice_record(int on)
{
    char j[128]; int n = snprintf(j, sizeof j, "{\"frontEndInfo\":{\"intent\":\"%s\",\"wakeType\":\"buttonPress\"}}",
                                 on ? "stopVoiceRecognize" : "startVoiceRecognize");
    return dm_on && dm_send_record(&dm, 1, 2, (const uint8_t *)j, (size_t)n) == 0;
}

/* 14.8: a HiCar car key (module 1 type 509, HotKeyManager): HOME, MEDIA, NAVIGATION (TEL, BACK) */
static long long kb_hot;
static void hot_key(int code, const char *name)
{
    char j[48]; int n = snprintf(j, sizeof j, "{\"KEYCODE\":\"%s\"}", name);
    int ok = dm_on && dm_send_record(&dm, 1, 509, (const uint8_t *)j, (size_t)n) == 0;
    lg("KEYS: %s (code %d): HiCar key %s %s (module 1 type 509: %s)", knob_name(code), code, name,
       ok ? "sent" : "NOT sent (no device session)", j);
    if (ok) kb_hot++; else kb_unmapped++;
}

static void knob_read(void)
{
    struct input_event ev[16]; ssize_t n = read(kb_fd, ev, sizeof ev); int i;
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) { lg("KEYS: %s ended (%s)", opt.keys_dev, n < 0 ? strerror(errno) : "no more events"); knob_close(); return; }
    for (i = 0; i < (int)(n / (ssize_t)sizeof ev[0]); i++) {
        int a;
        if (ev[i].type != EV_KEY) continue;
        kb_events++;
        /* 14.6: while hidden every key the unit sends is logged with its time (the car: HiCar could not
         * be brought back after the car icon; how the unit's HOME arrives, held or not, is unknown) */
        if (view_hidden && kb_hidden_logged < 300) {
            kb_hidden_logged++;
            lg("KEYS (hidden): %s (code %d) %s", knob_name(ev[i].code), ev[i].code,
               ev[i].value == 1 ? "down" : ev[i].value == 0 ? "up" : "repeat");
        }
        if (ev[i].code == KEY_HOME && (opt.home_hold_ms > 0 || opt.hot_keys)) {
            if (ev[i].value == 1) kb_home_down = since();
            else if (ev[i].value == 0 && kb_home_down > 0) {
                int held = opt.home_hold_ms > 0 && (since() - kb_home_down) * 1000 >= opt.home_hold_ms;
                /* 14.6: two HOME presses within 0.6 s do the same (if the unit cannot report a held key) */
                int dbl = view_hidden && !held && !opt.hot_keys && kb_home_last_up > 0 && since() - kb_home_last_up <= 0.6;   /* 14.8: off with hot keys */
                kb_home_last_up = dbl || held ? 0 : since();
                lg("KEYS: home (code 102) %s release after %.2f s%s", held ? "long" : dbl ? "double" : "short",
                   kb_home_down > 0 ? since() - kb_home_down : 0.0, view_hidden ? " (HiCar hidden)" : "");
                kb_home_down = 0;
                if (view_hidden && (held || dbl)) { view_show(held ? "a long HOME" : "a double HOME"); return; }
                if (!view_hidden && opt.hot_keys) hot_key(KEY_HOME, "HOME");   /* 14.8 */
                else if (!view_hidden && opt.key_home > 0) { knob_send(1, opt.key_home); knob_send(0, opt.key_home); }
            }
            continue;
        }
        if (view_hidden) continue;   /* 14: hidden: the unit has every other key */
        a = knob_android(ev[i].code);
        if (a < 0 && ev[i].code == KEY_G && opt.voice_cmd > 0) {   /* 14.2: HiCar's own voice command */
            if (ev[i].value == 1) {
                int on = dm_on ? dm.voice_state : 0;
                /* 14.7: inside "frontEndInfo": sb/a.d reads root.optJSONObject("frontEndInfo") and drops
                 * the record silently without it (run 014: 4 starts at the top level, no answer) */
                int ok = voice_record(on);
                lg("KEYS: wheel voice (code %d) down: VOICE %s %s (module 1 type 2: {\"frontEndInfo\":{\"intent\":\"%s\",\"wakeType\":\"buttonPress\"}}; voice %d)",
                   ev[i].code, on ? "STOP" : "START", ok ? "sent" : "NOT sent (no device session)",
                   on ? "stopVoiceRecognize" : "startVoiceRecognize", on);
                if (!ok) kb_unmapped++;
            }
            continue;
        }
        if (opt.hot_keys && (ev[i].code == KEY_E || ev[i].code == KEY_R)) {   /* 14.8: music / navigation as HiCar's keys */
            if (ev[i].value == 1) hot_key(ev[i].code, ev[i].code == KEY_E ? "MEDIA" : "NAVIGATION");
            continue;
        }
        if (ev[i].code == KEY_BACKSPACE && opt.back_voice) {   /* 14.8: BACK closes 小艺 while it is on */
            static int back_closed;   /* the press closed 小艺: its release sends nothing either */
            if (ev[i].value == 1 && dm_on && dm.voice_state) {
                int ok = voice_record(1);
                lg("KEYS: back (code %d) down while 小艺 is on: VOICE STOP %s (voice %d)", ev[i].code,
                   ok ? "sent" : "NOT sent (no device session)", dm.voice_state);
                if (ok) { back_closed = 1; continue; }
            } else if (back_closed) {
                if (ev[i].value == 0) back_closed = 0;
                continue;
            }
        }
        if (a < 0 && (ev[i].code == KEY_Z || ev[i].code == KEY_X || ev[i].code == KEY_G)) {   /* 12.6 */
            static int held[3];   /* what the press sent, so the release sends the same key */
            int slot = ev[i].code == KEY_Z ? 0 : ev[i].code == KEY_X ? 1 : 2, w = 0; const char *why = "";
            if (ev[i].value == 1) {
                w = wheel_key(ev[i].code, &why);
                lg("KEYS: %s (code %d) down: %s -> %s%d (call %d, voice %d)", knob_name(ev[i].code), ev[i].code, why,
                   w > 0 ? "Android " : "not sent ", w, dm_on ? dm.call_state : 0, dm_on ? dm.voice_state : 0);
                held[slot] = w;
                if (w > 0) knob_send(1, w); else kb_unmapped++;
            } else if (ev[i].value == 0) {
                lg("KEYS: %s (code %d) up%s", knob_name(ev[i].code), ev[i].code, held[slot] > 0 ? "" : " (nothing was sent)");
                if (held[slot] > 0) knob_send(0, held[slot]);
                held[slot] = 0;
            }
            continue;
        }
        lg("KEYS: %s (code %d) %s -> %s%d", knob_name(ev[i].code), ev[i].code,
           ev[i].value == 1 ? "down" : ev[i].value == 0 ? "up" : "repeat", a < 0 ? "not mapped " : "Android ", a < 0 ? 0 : a);
        if (a == -2 && ev[i].value == 1) {
            /* 12.3: the unit's own buttons (run 025: HOME 102 and E / R / T 18-20 = music, navigation,
             * favourites; the grab swallowed them): leave HiCar, the unit gets screen and knob back */
            kb_exit++;
            if (since() < view_until) { lg("KEYS: unit button (code %d): leaving HiCar, the screen and the knob go back to the unit", ev[i].code); view_until = since(); }
        }
        if (a < 0) { kb_unmapped++; continue; }
        if (ev[i].code == KEY_BACKSPACE && !opt.hot_keys && ap_can_switch()) {   /* diagnostic probe only */
            if (ev[i].value == 1) kb_back_down = since();
            else if (ev[i].value == 0) {
                if (kb_back_down > 0 && since() - kb_back_down >= 1.5) ap_switch_out();
                else { knob_send(1, a); knob_send(0, a); }
                kb_back_down = 0;
            }
            continue;
        }
        if (ev[i].value == 2) continue;              /* auto-repeat: the key is already down */
        knob_send(ev[i].value != 0, a);
    }
}

static void ap_live(int on);   /* 12: the audio player, with the live view */

static int view_fast;   /* 13.1: the phone or the stick is gone: do not wait for the viewer to drain */
/* 14: view_hidden, view_hides: declared with the viewer above */
static int view_w, view_h, view_fps;
static void knob_watch(void);

static void view_stop(void)
{
    int i; FILE *f; char line[300];
    knob_close();
    ap_live(0);
    if (view_pid < 0) return;
    if (view_fd >= 0) { close(view_fd); view_fd = -1; }
    if (view_fast && kill(view_pid, 0) == 0) kill(view_pid, SIGTERM);   /* it restores the GUI on SIGTERM too (10.2) */
    for (i = 0; i < 80 && kill(view_pid, 0) == 0; i++) usleep(100000);   /* SIGCHLD is ignored: reaped by the kernel */
    if (kill(view_pid, 0) == 0) { lg("view: the viewer did not end, SIGTERM"); kill(view_pid, SIGTERM); usleep(500000); }
    view_pid = -1;
    if (opt.view_gui_alpha >= 0) {   /* 10.2: the viewer turns fb0's global alpha off at its end; again here in case it did not */
        struct { int enable; int alpha; } ga = { 0, 255 }; int fd = open("/dev/fb0", O_RDWR);
        if (fd >= 0) { int r = ioctl(fd, _IOW('F', 0x21, ga), &ga); lg("view: fb0 global alpha off again: %s", r ? strerror(errno) : "ok"); close(fd); }
        else lg("view: fb0: %s (nothing to restore)", strerror(errno));
    }
    if (opt.view_log[0] && (f = fopen(opt.view_log, "r"))) {
        while (fgets(line, sizeof line, f)) {
            char *r = strstr(line, "RESULT ");
            if (r) { r[strcspn(r, "\n")] = 0; snprintf(view_result, sizeof view_result, "%s", r + 7); }
        }
        fclose(f);
    }
    lg("VIEW: live view ended: %lld frames to the viewer, %lld dropped (pipe full), %lld skipped before the first key frame; viewer: %s",
       view_frames, view_drops, view_skipped, view_result[0] ? view_result : "no result line");
}

/* 14: the car icon: the unit's screen and knob come back while the phone's session, its sound and the
 * microphone go on (the video still comes in and is dropped); the knob is only watched, for the next
 * long HOME. The viewer gets SIGTERM, which gives the GUI back as at its end (10.2). */
static int view_hidden_by_phone;   /* 14.2: hidden by the car icon in HiCar (the phone's 103 action 202) */
/* 14.12: the reverse camera (hicar-button.js tells /camera-on.gif and /camera-off.gif). User, after car
 * run 030: HiCar covered the camera picture while reversing. The camera needs the overlay the viewer
 * holds, so the viewer goes, as for the car icon; nothing shows HiCar again while the camera is on, and
 * when it goes HiCar comes back if the camera was what hid it. */
static int cam_on, view_hidden_by_camera; static long cam_ons;
static void view_hide(const char *why)
{
    int i; double t = since();
    if (view_pid < 0 || view_hidden) return;
    view_hidden = 1; view_hides++;
    knob_close();
    if (view_fd >= 0) { close(view_fd); view_fd = -1; }
    if (opt.view_gui_alpha >= 0) {   /* 14.12: the GUI first (the viewer does the same on SIGTERM) */
        struct { int enable; int alpha; } ga = { 0, 255 }; int fd = open("/dev/fb0", O_RDWR);
        if (fd >= 0) { ioctl(fd, _IOW('F', 0x21, ga), &ga); close(fd); }
    }
    if (kill(view_pid, 0) == 0) kill(view_pid, SIGTERM);
    /* 14.12: viewer 7 takes its pipeline down on SIGTERM, which gives the VPU instance back (the unit has
     * 3); a SIGKILL may keep it taken (car run 030), so it gets 6 s first and a SIGKILL is logged */
    for (i = 0; i < 60 && kill(view_pid, 0) == 0; i++) usleep(100000);
    if (kill(view_pid, 0) == 0) { kill(view_pid, SIGKILL); lg("view: the viewer did not end in 6 s after SIGTERM: SIGKILL (its VPU instance may stay taken)"); }
    view_pid = -1;
    view_hidden_by_phone = !strcmp(why, "the car icon in HiCar");
    view_hidden_by_camera = !strcmp(why, "the reverse camera");
    lg("VIEW: hidden by %s (%lld): the unit's screen and knob are back, HiCar's sound and session go on (viewer gone in %.1f s)",
       why, view_hides, since() - t);
    knob_watch();
}

static void view_show(const char *why)
{
    if (!view_hidden) return;
    if (cam_on) { lg("VIEW: not shown by %s: the reverse camera is on", why); return; }   /* 14.12 */
    knob_close();
    if (view_start(view_w, view_h, view_fps) == 0) {
        view_hidden = 0;
        lg("VIEW: shown again by %s (from the next key frame)", why);
        if (view_hidden_by_phone && dm_on) dm_display_status(&dm, 203);   /* 14.2: tell the phone it is shown again */
        view_hidden_by_phone = 0; view_hidden_by_camera = 0;
        knob_open();
    } else { lg("VIEW: could not show HiCar again"); knob_watch(); }
}

/* ---- 14.7: the HiCar button in the home screen (hicar-button.js, guimount.sh) ---------------
 * A one-shot HTTP/1.0 listener on 127.0.0.1:button_port, served from the session loop. The GUI
 * loads images: /state.gif answers 200 (a 1x1 GIF) while a HiCar picture exists (shown or hidden by
 * HOME / the car icon), else 404, so the button shows only then; /show.gif shows HiCar again. */
static int bt_ls = -1, bt_failed, bt_last = -1; static long bt_states, bt_shows, bt_views;
static const unsigned char bt_gif[43] = {
    0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 1, 0, 1, 0, 0x80, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff,
    0x21, 0xf9, 4, 1, 0, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0, 0x3b };
static void button_open(void)
{
    struct sockaddr_in a; int one = 1;
    if (opt.button_port <= 0 || bt_ls >= 0 || bt_failed) return;
    if ((bt_ls = socket(AF_INET, SOCK_STREAM, 0)) < 0) { bt_failed = 1; return; }
    setsockopt(bt_ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((unsigned short)opt.button_port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(bt_ls, (struct sockaddr *)&a, sizeof a) != 0 || listen(bt_ls, 4) != 0) {
        lg("BUTTON: cannot listen on 127.0.0.1:%d (%s): no home screen button", opt.button_port, strerror(errno));
        close(bt_ls); bt_ls = -1; bt_failed = 1; return;
    }
    fcntl(bt_ls, F_SETFL, fcntl(bt_ls, F_GETFL) | O_NONBLOCK);
    lg("BUTTON: listening on 127.0.0.1:%d for the home screen's HiCar button", opt.button_port);
}
static void button_close(void) { if (bt_ls >= 0) { close(bt_ls); bt_ls = -1; } }
static void button_serve(void)
{
    static const char ok_h[] = "HTTP/1.0 200 OK\r\nContent-Type: image/gif\r\nContent-Length: 43\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    static const char no_h[] = "HTTP/1.0 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 0\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    char req[512]; ssize_t n = -1; int fd, have, ok = 0, show; struct pollfd q;
    if ((fd = accept(bt_ls, NULL, NULL)) < 0) return;
    q.fd = fd; q.events = POLLIN; q.revents = 0;
    if (poll(&q, 1, 300) > 0) n = recv(fd, req, sizeof req - 1, 0);
    if (n <= 0) { close(fd); return; }
    req[n] = 0;
    have = view_pid >= 0 || view_hidden;
    show = !strncmp(req, "GET /show.gif", 13);
    if (show) {
        bt_shows++;
        lg("BUTTON: the home screen's HiCar button (%ld): %s", bt_shows,
           view_hidden ? "HiCar is hidden: showing it" : have ? "HiCar is on screen already" : "no HiCar picture yet");
        if (view_hidden) view_show("the HiCar button");
        ok = have;
    } else if (!strncmp(req, "GET /state.gif", 14)) {
        bt_states++; ok = have;
        if (ok != bt_last) lg("BUTTON: the home screen asks (%ld): %s", bt_states, ok ? "HiCar picture: button on" : "no HiCar picture: button off");
        bt_last = ok;
    } else if (!strncmp(req, "GET /view.gif", 13)) {   /* 14.13: is HiCar's picture on screen (volume bar over it)? */
        bt_views++; ok = view_pid >= 0 && !view_hidden;
    } else if (!strncmp(req, "GET /camera-on.gif", 18)) {   /* 14.12: the GUI went to the reverse camera */
        ok = 1;
        if (!cam_on) {
            cam_on = 1; cam_ons++;
            lg("CAMERA: the reverse camera is on (%ld)%s", cam_ons, view_pid >= 0 && !view_hidden ? ": hiding HiCar" : view_hidden ? ": HiCar is hidden already" : "");
            if (view_pid >= 0 && !view_hidden) view_hide("the reverse camera");
        }
    } else if (!strncmp(req, "GET /camera-off.gif", 19)) {
        ok = 1;
        if (cam_on) {
            cam_on = 0;
            lg("CAMERA: the reverse camera is off%s", view_hidden && view_hidden_by_camera ? ": showing HiCar again" : "");
            if (view_hidden && view_hidden_by_camera) view_show("the end of the reverse camera");
        }
    }
    if (send(fd, ok ? ok_h : no_h, ok ? sizeof ok_h - 1 : sizeof no_h - 1, MSG_NOSIGNAL) > 0 && ok)
        (void)send(fd, bt_gif, sizeof bt_gif, MSG_NOSIGNAL);
    close(fd);
}

/* ---- 10.1: the phone's audio (logged and the first AAC stream recorded, not played) ---------
 * After the speaker SETUP the phone sends to opt.audio_port: UDP for HiCar 14 (TCP for newer
 * ones). Each unit is tried as "AB BE16(len) IV16 ciphertext", as "IV16 ciphertext" and as plain
 * RTP; the decrypted RTP (version 2) carries the bus in the SSRC (low 16 bits - 1000; high 16
 * bits = Android usage) and, for AAC, ADTS frames. The ADTS payloads of the first stream go to
 * opt.audio_out. */
static int au_ls = -1, au_us = -1, au_fd = -1;
static uint8_t au_buf[70000]; static size_t au_have;
static long long au_udp, au_udp_bytes, au_tcp_bytes, au_rtp, au_unknown, au_adts_bytes;
static uint32_t au_ssrc[8]; static long long au_ssrc_n[8]; static int au_nssrc, au_first_set;
static uint32_t au_first_ssrc; static const char *au_framing = "";
static FILE *au_file;
/* 12.2: when each stream last sent, and each stream's own recording (audio-SSRC.aac / .pcm) */
static double au_last[8]; static FILE *au_sfile[8]; static long long au_sbytes[8]; static char au_sdir[PATH_MAX];

/* ---- 12: playing it (hicar-view --audio, a child fed through a pipe like the live view) -------
 * Every stream carries ADTS AAC (48 kHz stereo); most put a 12-byte header in front of each frame
 * (run 023: "00 03 01 01 00 00 00 00 00 04 03 55", the last two bytes the frame length).
 * 12.2: one run tries as much as it can:
 *  - the player starts with the first sound during the live view, in the mode the data needs
 *    (ADTS -> AAC with the unit's decoder, otherwise PCM when PCM was asked), and is restarted when
 *    the data changes kind;
 *  - outputs: audio_stream / audio_device are paired lists (MLENT + entertainmentMl, USB +
 *    entertainmentUsb); when the player cannot start or fails, the next output is used for the next
 *    sound; a long press (1.5 s) of the knob's BACK button switches to the next output by hand;
 *  - codecs: audio_codecs is asked for in turn: the next one after a data session that brought
 *    nothing, or when the unit cannot decode the current one;
 *  - streams: the phone changes SSRC as it goes (run 023: 0x203e8 for 12 packets, 0x203e9, 0x3e9,
 *    0x45e8, 0x5e8, one after the other): the player follows a stream that (re)starts, or another
 *    one once the current one has been quiet for a second. */
#define AP_MAX_OUT 4
static pid_t ap_pid = -1;
static int ap_fd = -1, ap_cap, ap_locked, ap_on, ap_mode, ap_starts, ap_nout, ap_out, aac_broken;
static char ap_streams[AP_MAX_OUT][32], ap_devs[AP_MAX_OUT][64];
static uint32_t ap_ssrc;
static double ap_last;
static long long ap_frames, ap_drops, ap_switches, ap_unframed, ap_run_frames, ap_aac, ap_pcm, ap_manual;
static char ap_result[300], ap_runs[600];
static int ap_played;   /* some player said PLAYED */
/* codecs asked for (1 = PCM, 0 = AAC) and the data sessions so far */
static int ac_list[4], ac_n, ac_idx, ac_trig, ac_tear, ac_open, ac_sess_pcm;
static long long ac_rtp0;
static char ac_tries[300];

static const char *ac_name(int pcm) { return pcm ? "PCM" : "AAC"; }

/* 12.3: what car run 025 showed every music payload to be (each byte accounted for):
 *   00 03 01 01 00 00 00 00 00 04 | BE16 L | L bytes (one ADTS frame) | 4-byte tail
 * (the tail is 08 00 00 00 on the music stream, 00 02 00 00 on another). 12.2 took L to be the
 * rest of the payload, never matched, and played AAC as PCM. Here: the frame alone, whatever
 * follows it; a payload without that header is returned as it is. */
static void au_unwrap(const uint8_t **p, size_t *n)
{
    size_t L;
    if (*n <= 12 || (*p)[0] || (*p)[1] != 3) return;
    L = (size_t)((*p)[10] << 8 | (*p)[11]);
    if (!L || 12 + L > *n) return;
    *p += 12; *n = L;
}
static int ac_pcm_now(void) { return ac_n ? ac_list[ac_idx] || aac_broken : opt.audio_pcm; }

/* the lists from the configuration (audio_codecs, audio_stream / audio_device) */
static void ap_setup(void)
{
    char buf[160], *t, *sv = NULL; int n = 0;
    snprintf(buf, sizeof buf, "%s", opt.audio_codecs[0] ? opt.audio_codecs : opt.audio_pcm ? "pcm" : "aac");
    for (t = strtok_r(buf, ", ", &sv); t && ac_n < 4; t = strtok_r(NULL, ", ", &sv)) {
        if (!strcasecmp(t, "pcm")) ac_list[ac_n++] = 1;
        else if (!strcasecmp(t, "aac")) ac_list[ac_n++] = 0;
    }
    if (!ac_n) ac_list[ac_n++] = opt.audio_pcm;
    snprintf(buf, sizeof buf, "%s", opt.audio_stream);
    for (sv = NULL, t = strtok_r(buf, ", ", &sv); t && n < AP_MAX_OUT; t = strtok_r(NULL, ", ", &sv)) snprintf(ap_streams[n++], sizeof ap_streams[0], "%s", t);
    if (!n) snprintf(ap_streams[n++], sizeof ap_streams[0], "-");
    ap_nout = n; n = 0;
    snprintf(buf, sizeof buf, "%s", opt.audio_dev);
    for (sv = NULL, t = strtok_r(buf, ", ", &sv); t && n < AP_MAX_OUT; t = strtok_r(NULL, ", ", &sv)) snprintf(ap_devs[n++], sizeof ap_devs[0], "%s", t);
    if (!n) snprintf(ap_devs[n++], sizeof ap_devs[0], "default");
    for (; n < ap_nout; n++) memcpy(ap_devs[n], ap_devs[n - 1], sizeof ap_devs[0]);   /* fewer devices: the last again */
    for (; ap_nout < n; ap_nout++) memcpy(ap_streams[ap_nout], ap_streams[ap_nout - 1], sizeof ap_streams[0]);   /* fewer streams */
}

static void ap_describe(char *out, size_t cap)
{
    size_t o = 0; int i;
    for (i = 0; i < ap_nout && o < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%s%s + %s", i ? ", " : "", ap_streams[i], ap_devs[i]);
    for (i = 0; i < ac_n && o < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%s%s", i ? "," : "; codecs ", ac_name(ac_list[i]));
}

/* the codec the next data session asks for */
static void ac_next(const char *why)
{
    int k, from = ac_idx;
    for (k = 1; k <= ac_n; k++) {
        int j = (ac_idx + k) % ac_n;
        if (ac_list[j] == 0 && aac_broken) continue;
        ac_idx = j; break;
    }
    if (ac_list[ac_idx] == 0 && aac_broken) {   /* only AAC listed and it cannot play: PCM anyway */
        lg("AUDIO TRY: %s; only AAC is listed and the unit cannot play it: PCM is asked next", why);
        dm.c.audio_pcm = 1; return;
    }
    dm.c.audio_pcm = ac_list[ac_idx];
    lg("AUDIO TRY: %s; the next data session asks for %s%s", why, ac_name(ac_list[ac_idx]), ac_idx == from && ac_list[from] == ac_list[ac_idx] ? " again" : "");
}

/* after any DMSDP event: data sessions opened / ended (their SETUP went out with dm.c.audio_pcm) */
static void au_tick(void)
{
    if (!dm_on) return;
    if (dm.audio_triggers > ac_trig) {
        ac_trig = dm.audio_triggers; ac_open = 1; ac_sess_pcm = dm.c.audio_pcm; ac_rtp0 = au_rtp;
        lg("AUDIO TRY %d: the phone opened a data session; %s asked for", ac_trig, ac_name(ac_sess_pcm));
    }
    if (dm.audio_teardowns > ac_tear) {
        long long got = au_rtp - ac_rtp0; size_t o = strlen(ac_tries);
        ac_tear = dm.audio_teardowns;
        if (!ac_open) return;
        ac_open = 0;
        if (o < sizeof ac_tries) snprintf(ac_tries + o, sizeof ac_tries - o, "%s%s %lld", o ? ", " : "", ac_name(ac_sess_pcm), got);
        lg("AUDIO TRY %d ended: %lld packet(s) with %s", ac_trig, got, ac_name(ac_sess_pcm));
        if (!got) ac_next("nothing came in that session");
    }
}

static pid_t ap_spawn(int mode, const char *device, const char *stream, const char *log,
                      int require_focus, int *output, int *capacity)
{
    int pfd[2]; pid_t pid; char ss[12];
    if (pipe(pfd)) { lg("PLAY: pipe: %s", strerror(errno)); return -1; }
    if (fcntl(pfd[1], F_SETPIPE_SZ, 256 << 10) < 0) lg("PLAY: pipe size: %s", strerror(errno));
    *capacity = fcntl(pfd[1], F_GETPIPE_SZ);
    if (*capacity <= 0) *capacity = 65536;
    if (fcntl(pfd[1], F_SETFL, O_NONBLOCK) < 0) {
        close(pfd[0]); close(pfd[1]); return -1;
    }
    snprintf(ss, sizeof ss, "%d", child_seconds(5));
    pid = fork();
    if (pid == 0) {
        int fd; char lp[1024]; const char *old = getenv("LD_LIBRARY_PATH");
        dup2(pfd[0], 0);
        for (fd = 3; fd < 1024; fd++) close(fd);
        /* the AAC decoder plugin needs the codec libraries the unit's /etc/profile adds; a stick run may not have them */
        snprintf(lp, sizeof lp, "/usr/lib/imx-mm/audio-codec:/usr/lib/imx-mm/audio-codec/wrap:/usr/lib/imx-mm/parser:/jci/lib%s%s",
                 old && *old ? ":" : "", old ? old : "");
        setenv("LD_LIBRARY_PATH", lp, 1);
        /* 12.1: GStreamer's own warnings (why a plugin or element is missing) into the player's log */
        setenv("GST_DEBUG", "*:2", 1); setenv("GST_DEBUG_NO_COLOR", "1", 1);
        if (log[0] && (fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644)) >= 0) { dup2(fd, 2); close(fd); }
        {
            const char *args[16]; int k = 0;
            args[k++] = opt.view; args[k++] = "--audio"; args[k++] = device; args[k++] = "--am-stream"; args[k++] = stream;
            args[k++] = "--seconds"; args[k++] = ss;
            if (mode == 2) args[k++] = "--pcm";
            if (require_focus) args[k++] = "--require-focus";
            else if (opt.music_gain_db[0] && strcmp(opt.music_gain_db, "0")) { args[k++] = "--gain-db"; args[k++] = opt.music_gain_db; }   /* 14.14: music only */
            if (log[0]) { args[k++] = "--log"; args[k++] = log; }
            args[k] = NULL;
            execv(opt.view, (char *const *)args);
        }
        _exit(127);
    }
    close(pfd[0]);
    if (pid < 0) { close(pfd[1]); lg("PLAY: fork: %s", strerror(errno)); return -1; }
    *output = pfd[1];
    return pid;
}

static void ap_start(int mode)
{
    if (ap_pid >= 0 || ap_starts >= 8) return;
    ap_pid = ap_spawn(mode, ap_devs[ap_out], ap_streams[ap_out], opt.audio_log, 0, &ap_fd, &ap_cap);
    if (ap_pid < 0) return;
    ap_mode = mode; ap_starts++; ap_run_frames = 0; ap_result[0] = 0;
    lg("PLAY: player %d started: %s to %s (focus %s), pid %d, pipe %d bytes", ap_starts, mode == 2 ? "PCM" : "AAC",
       ap_devs[ap_out], ap_streams[ap_out], (int)ap_pid, ap_cap);
}

/* the player is gone (we closed its input, or it ended by itself): what it said, and what next */
static void ap_finish(int by_itself)
{
    FILE *f; char line[400]; size_t o; int mode = ap_mode;
    if (ap_fd >= 0) { close(ap_fd); ap_fd = -1; }
    ap_pid = -1; ap_mode = 0;
    if (opt.audio_log[0] && (f = fopen(opt.audio_log, "r"))) {   /* the last result line is this player's */
        while (fgets(line, sizeof line, f)) {
            char *r = strstr(line, "RESULT ");
            if (r) { r[strcspn(r, "\n")] = 0; snprintf(ap_result, sizeof ap_result, "%s", r + 7); }
        }
        fclose(f);
    }
    if (!strncmp(ap_result, "PLAYED", 6)) ap_played = 1;
    o = strlen(ap_runs);
    if (o < sizeof ap_runs)
        snprintf(ap_runs + o, sizeof ap_runs - o, "%s%s@%s %.*s %lld", o ? "; " : "", mode == 2 ? "PCM" : "AAC", ap_streams[ap_out],
                 (int)strcspn(ap_result[0] ? ap_result : "NO_RESULT", ":"), ap_result[0] ? ap_result : "NO_RESULT", ap_run_frames);
    lg("PLAY: player %d %s: %lld %s to it; player: %s", ap_starts, by_itself ? "ended by itself" : "ended",
       ap_run_frames, mode == 2 ? "PCM chunk(s)" : "AAC frame(s)", ap_result[0] ? ap_result : "no result line");
    if (!by_itself) return;
    if (mode == 1 && strstr(ap_result, "no AAC decoder")) {   /* the unit cannot decode AAC: ask for PCM from now on */
        aac_broken = 1;
        if (ac_list[ac_idx] == 0) ac_next("the unit has no working AAC decoder");
    } else if (ap_nout > 1) {
        ap_out = (ap_out + 1) % ap_nout;
        lg("PLAY: next sound goes to %s (focus %s)", ap_devs[ap_out], ap_streams[ap_out]);
    }
}

static void ap_stop_player(void)
{
    int i;
    if (ap_pid < 0) return;
    if (ap_fd >= 0) { close(ap_fd); ap_fd = -1; }   /* end of input: the player lets go of the focus and ends */
    for (i = 0; i < 80 && kill(ap_pid, 0) == 0; i++) usleep(100000);
    if (kill(ap_pid, 0) == 0) { lg("PLAY: the player did not end, SIGTERM"); kill(ap_pid, SIGTERM); for (i = 0; i < 50 && kill(ap_pid, 0) == 0; i++) usleep(100000); }
    ap_finish(0);
}

/* (12.2) long press of BACK: the next output, from the next sound on */
static void ap_switch_out(void)
{
    if (ap_nout < 2) return;
    ap_manual++;
    ap_stop_player();
    ap_out = (ap_out + 1) % ap_nout;
    lg("PLAY: switched by hand (long BACK) to %s (focus %s)", ap_devs[ap_out], ap_streams[ap_out]);
}

static int ap_can_switch(void) { return ap_on && ap_nout > 1; }

struct prompt_player {
    const char *device, *stream, *suffix;
    pid_t pid;
    int fd, cap, mode;
    double last, closing;
    unsigned sent, dropped;
};
static struct prompt_player prompts[] = {
    {.device = "vrGeneric", .stream = "SYSVR", .suffix = "voice", .pid = -1, .fd = -1},
    {.device = "informationNavi", .stream = "Navi", .suffix = "nav", .pid = -1, .fd = -1},
};

static void prompt_close(struct prompt_player *p, double now)
{
    if (p->fd < 0) return;
    close(p->fd);
    p->fd = -1;
    p->closing = now;
    lg("PROMPT %s: %u queued, %u dropped; releasing focus", p->stream, p->sent, p->dropped);
}

static void prompt_tick(void)
{
    double now = since();
    for (size_t i = 0; i < sizeof prompts / sizeof prompts[0]; i++) {
        struct prompt_player *p = &prompts[i];
        if (p->pid < 0) continue;
        if (kill(p->pid, 0) != 0) {
            prompt_close(p, now);
            p->pid = -1;
        } else if (p->fd >= 0 && now - p->last >= 1.0) prompt_close(p, now);
        else if (p->fd < 0 && now - p->closing >= 5.0) kill(p->pid, SIGTERM);
    }
}

/* the live view starts (on) / ends (off) */
static void ap_live(int on)
{
    char d[300];
    if (!opt.audio_play || !opt.audio || !opt.view[0]) return;
    if (on) { ap_on = 1; ap_describe(d, sizeof d); lg("PLAY: sound plays from its first packet on (outputs %s)", d); return; }
    ap_on = 0;
    for (size_t i = 0; i < sizeof prompts / sizeof prompts[0]; i++) prompt_close(&prompts[i], since());
    ap_stop_player();
}

static int ap_write(const uint8_t *p, size_t n)
{
    uint8_t h[4]; struct iovec v[2]; int queued = 0;
    if (ioctl(ap_fd, FIONREAD, &queued) < 0) queued = 0;
    if ((long long)queued + 4 + (long long)n > ap_cap) { ap_drops++; return 1; }
    h[0] = (uint8_t)(n >> 24); h[1] = (uint8_t)(n >> 16); h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n;
    v[0].iov_base = h; v[0].iov_len = 4; v[1].iov_base = (void *)p; v[1].iov_len = n;
    if (writev(ap_fd, v, 2) != (ssize_t)(4 + n)) {
        int i;
        lg("PLAY: the player stopped taking audio (%s)", strerror(errno));
        for (i = 0; i < 30 && kill(ap_pid, 0) == 0; i++) usleep(100000);
        ap_finish(1);
        return -1;
    }
    ap_frames++; ap_run_frames++;
    return 0;
}

static int adts_len(const uint8_t *p, size_t n)
{
    size_t len;
    if (n < 7 || p[0] != 0xff || (p[1] & 0xf6) != 0xf0) return 0;
    len = (size_t)(p[3] & 3) << 11 | (size_t)p[4] << 3 | p[5] >> 5;
    return len >= 7 && len <= n ? (int)len : 0;
}

static struct prompt_player *prompt_route(uint32_t ssrc)
{
    unsigned usage = ssrc >> 16, bus = (ssrc & 0xffffu) - 1000u;
    if (!opt.split_audio || dm.call_state) return NULL;
    /* Run 024: 0x4200 is the assistant bus. Bus 8 also carries media, even when 小艺 is open. */
    if (usage == 16 || bus == 0x4200) return &prompts[0];
    if (usage == 12 || (bus == 0 && usage == 1)) return &prompts[1];
    return NULL;
}

static void prompt_feed(struct prompt_player *p, const uint8_t *data, size_t len)
{
    int mode = adts_len(data, len) ? 1 : ac_sess_pcm || dm.c.audio_pcm ? 2 : 0;
    if (!mode || (mode == 1 && aac_broken) || (mode == 2 && len % 4)) return;
    double now = since();
    if (p->pid < 0) {
        char log[PATH_MAX + 16] = "";
        if (opt.audio_log[0]) snprintf(log, sizeof log, "%s.%s", opt.audio_log, p->suffix);
        p->pid = ap_spawn(mode, p->device, p->stream, log, 1, &p->fd, &p->cap);
        if (p->pid < 0) return;
        p->mode = mode;
        p->sent = p->dropped = 0;
        lg("PROMPT %s: %s to %s", p->stream, mode == 1 ? "AAC" : "PCM", p->device);
    }
    if (p->fd < 0 || p->mode != mode) { p->dropped++; return; }
    p->last = now;
    while (len) {
        size_t size = mode == 1 ? (size_t)adts_len(data, len) : len > 2048 ? 2048 : len;
        uint8_t head[4] = {size >> 24, size >> 16, size >> 8, size};
        struct iovec packet[] = {{head, sizeof head}, {(void *)data, size}};
        if (!size || size + sizeof head > PIPE_BUF) { p->dropped++; break; }
        if (writev(p->fd, packet, 2) == (ssize_t)(size + sizeof head)) p->sent++;
        else {
            p->dropped++;
            if (errno != EAGAIN && errno != EINTR) prompt_close(p, now);
            break;
        }
        data += size; len -= size;
    }
}

/* one RTP payload; fresh: its stream just (re)started (first packet, or after a second of quiet) */
static void ap_feed(uint32_t ssrc, const uint8_t *p, size_t n, int fresh)
{
    int kind; size_t off = 0;
    if (!ap_on) return;
    struct prompt_player *prompt = prompt_route(ssrc);
    if (prompt) { prompt_feed(prompt, p, n); return; }
    if (ap_pid >= 0 && kill(ap_pid, 0) != 0) {   /* it ended by itself */
        int i; for (i = 0; i < 10 && ap_fd >= 0 && kill(ap_pid, 0) == 0; i++) usleep(50000);
        ap_finish(1);
    }
    if (!ap_locked || (ssrc != ap_ssrc && (fresh || since() - ap_last > 1.0))) {
        if (ap_locked) ap_switches++;
        lg("PLAY: following stream SSRC 0x%08x%s", ssrc, !ap_locked ? "" : fresh ? " (it started)" : " (the previous one went quiet)");
        ap_locked = 1; ap_ssrc = ssrc;
    }
    if (ssrc != ap_ssrc) return;
    ap_last = since();
    kind = adts_len(p, n) ? 1 : ac_sess_pcm || dm.c.audio_pcm ? 2 : 0;
    if (!kind) { if (ap_unframed++ < 3) lg("PLAY: %zu-byte payload of SSRC 0x%08x is neither ADTS nor asked-for PCM: not played", n, ssrc); return; }
    if (kind == 1 && aac_broken) { if (ap_unframed++ < 3) lg("PLAY: AAC from SSRC 0x%08x, but the unit cannot decode it: not played", ssrc); return; }
    if (ap_pid >= 0 && ap_mode != kind) { lg("PLAY: the data is %s now: player restarted", kind == 2 ? "PCM" : "AAC"); ap_stop_player(); }
    if (ap_pid < 0) {
        if (ap_starts >= 8) return;
        ap_start(kind);
        if (ap_pid < 0) return;
        if (kind == 2) { char hx[2 * 24 + 1]; nb_hex(p, n > 24 ? 24 : n, 0, hx); lg("PLAY: first PCM payload %zu bytes: %s ...", n, hx); }
    }
    if (kind == 2) { if (!ap_write(p, n)) ap_pcm++; return; }
    while (off < n) {
        int len = adts_len(p + off, n - off);
        if (!len) { if (ap_unframed++ < 3) lg("PLAY: %zu bytes after the ADTS frames of SSRC 0x%08x skipped", n - off, ssrc); break; }
        int r = ap_write(p + off, (size_t)len);
        if (r < 0) return;
        if (!r) ap_aac++;
        off += (size_t)len;
    }
}

static int au_rtp_check(const uint8_t *r, size_t n, size_t *hl)
{
    size_t h;
    if (n < 12 || r[0] >> 6 != 2) return 0;
    h = 12 + 4 * (size_t)(r[0] & 15);
    if (r[0] & 0x10) { if (h + 4 > n) return 0; h += 4 + 4 * (size_t)(r[h + 2] << 8 | r[h + 3]); }
    if (h >= n) return 0;
    *hl = h;
    return 1;
}

static void au_unit(const uint8_t *p, size_t n, const char *via)
{
    static uint8_t dec[70000]; const uint8_t *r = NULL; size_t rn = 0, hl = 0; const char *how = NULL; char hx[2 * 32 + 1];
    long long total = au_rtp + au_unknown;
    if (n >= 3 + 16 + 12 && p[0] == 0xAB && (size_t)(p[1] << 8 | p[2]) == n - 3 && n - 19 <= sizeof dec) {
        hc_aes_ctr(auth.key, p + 3, p + 19, n - 19, dec);
        if (au_rtp_check(dec, n - 19, &hl)) { r = dec; rn = n - 19; how = "AB BE16 IV16 AES-CTR(RTP)"; }
    }
    if (!r && n >= 16 + 12 && n - 16 <= sizeof dec) {
        hc_aes_ctr(auth.key, p, p + 16, n - 16, dec);
        if (au_rtp_check(dec, n - 16, &hl)) { r = dec; rn = n - 16; how = "IV16 AES-CTR(RTP)"; }
    }
    if (!r && au_rtp_check(p, n, &hl)) { r = p; rn = n; how = "plain RTP"; }
    if (!r) {
        au_unknown++;
        if (au_unknown <= 5 || au_unknown % 500 == 0) {
            nb_hex(p, n > 32 ? 32 : n, 0, hx);
            lg("audio: %s unit #%lld, %zu bytes, not recognised: %s%s", via, au_unknown, n, hx, n > 32 ? " ..." : "");
        }
        return;
    }
    {
        uint32_t ssrc = (uint32_t)r[8] << 24 | (uint32_t)r[9] << 16 | (uint32_t)r[10] << 8 | r[11];
        int i, pt = r[1] & 0x7f, seq = r[2] << 8 | r[3]; const uint8_t *pl = r + hl, *u = pl; size_t pn = rn - hl, un = pn;
        int adts;
        au_unwrap(&u, &un);   /* 12.3: the frame inside the phone's header and tail */
        adts = un >= 7 && u[0] == 0xff && (u[1] & 0xf0) == 0xf0;
        au_rtp++;
        au_framing = how;
        for (i = 0; i < au_nssrc && au_ssrc[i] != ssrc; i++) ;
        if (i == au_nssrc && au_nssrc < 8) {
            au_ssrc[au_nssrc] = ssrc; au_ssrc_n[au_nssrc] = 0; au_nssrc++;
            lg("AUDIO STREAM: SSRC 0x%08x (bus %d, usage %u), PT %d, %s, first payload %s", ssrc, (int)(ssrc & 0xffff) - 1000,
               (unsigned)(ssrc >> 16), pt, how, adts ? "AAC (ADTS)" : "not ADTS");
        }
        if (i < 8) au_ssrc_n[i]++;
        if (total < 5 || au_rtp % 1000 == 0) {
            nb_hex(pl, pn > 16 ? 16 : pn, 0, hx);
            lg("audio: %s unit %zu bytes, %s: PT %d seq %d SSRC 0x%08x, payload %zu bytes %s ...", via, n, how, pt, seq, ssrc, pn, hx);
        }
        {   /* 12.2: (re)started streams, and every stream recorded on its own (12.3: the frames alone) */
            int fresh = i >= 8 || au_ssrc_n[i] == 1 || since() - au_last[i] > 1.0;
            if (i < 8) {
                const uint8_t *q = u; size_t qn = un;
                au_last[i] = since();
                if (!au_sfile[i] && au_sdir[0] && au_ssrc_n[i] == 1) {
                    char fn[PATH_MAX + 40];
                    snprintf(fn, sizeof fn, "%s/audio-%08x.%s", au_sdir, ssrc, qn >= 2 && q[0] == 0xff && (q[1] & 0xf6) == 0xf0 ? "aac" : "pcm");
                    if (!(au_sfile[i] = fopen(fn, "wb"))) lg("audio: %s: %s", fn, strerror(errno));
                }
                if (au_sfile[i] && au_sbytes[i] < 16LL * 1024 * 1024 && fwrite(q, 1, qn, au_sfile[i]) == qn) au_sbytes[i] += (long long)qn;
            }
            ap_feed(ssrc, u, un, fresh);   /* 12 */
        }
        if (adts && !au_first_set) { au_first_set = 1; au_first_ssrc = ssrc; }
        if (adts && au_first_set && ssrc == au_first_ssrc && au_file && au_adts_bytes < 8 * 1024 * 1024) {
            if (fwrite(u, 1, un, au_file) == un) au_adts_bytes += (long long)un;
        }
    }
}

static void au_udp_read(void)
{
    static uint8_t b[70000]; ssize_t n = recv(au_us, b, sizeof b, 0);
    if (n <= 0) return;
    if (!au_udp++) lg("AUDIO: first UDP datagram (%zd bytes)", n);
    au_udp_bytes += n;
    au_unit(b, (size_t)n, "UDP");
}

static void au_tcp_read(void)
{
    ssize_t n = recv(au_fd, au_buf + au_have, sizeof au_buf - au_have, 0);
    if (n <= 0) {
        if (n == 0 || errno != EINTR) { lg("audio: the phone closed the TCP audio connection (%lld bytes)", au_tcp_bytes); close(au_fd); au_fd = -1; }
        return;
    }
    if (!au_tcp_bytes) { char hx[2 * 32 + 1]; nb_hex(au_buf + au_have, n > 32 ? 32 : (size_t)n, 0, hx); lg("AUDIO: first TCP bytes: %s", hx); }
    au_tcp_bytes += n; au_have += (size_t)n;
    while (au_have >= 3 && au_buf[0] == 0xAB) {   /* AB BE16(len) unit */
        size_t len = (size_t)(au_buf[1] << 8 | au_buf[2]);
        if (au_have < 3 + len) break;
        au_unit(au_buf, 3 + len, "TCP");
        memmove(au_buf, au_buf + 3 + len, au_have - 3 - len); au_have -= 3 + len;
    }
    if (au_have && au_buf[0] != 0xAB) {            /* another framing: counted, shown once */
        if (au_unknown++ < 3) { char hx[2 * 32 + 1]; nb_hex(au_buf, au_have > 32 ? 32 : au_have, 0, hx); lg("audio: TCP data not in AB framing: %s", hx); }
        au_have = 0;
    }
    if (au_have == sizeof au_buf) au_have = 0;
}

/* ---- 13: the car's microphone for the phone (mic.h) -------------------------------------------
 * dmsdp says when the phone listens (PLAY, with its UDP port) and when it stops. Then mic_cmd
 * (arecord) captures S16LE 48 kHz mono, each 1024 samples go to both channels of one AAC frame
 * (vo-aacenc, 64 kbit/s) and out as one encrypted RTP packet from our audio port to the phone.
 * The log has the level every second (rms / peak, dBFS): whether the device hears anything at
 * all is the first unknown on the car. */
#define MC_MAXDEV 4
static pid_t mc_pid = -1;
static int mc_fd = -1, mc_on, mc_ndev, mc_dev, mc_dev_tries, mc_logged;
static char mc_devs[MC_MAXDEV][32];
static int mc_dev_peak[MC_MAXDEV] = { -960, -960, -960, -960 };
static unsigned mc_port;
static mic_enc *mc_enc;
static int16_t mc_pcm[MIC_FRAME * MIC_CHANNELS];
static size_t mc_have;                       /* mono samples in mc_pcm */
static uint8_t mc_odd; static int mc_has_odd;
static long long mc_origin_us, mc_offset_us;
static unsigned long long mc_samples;
static uint16_t mc_seq;
static long long mc_frames, mc_sent, mc_send_err, mc_enc_err, mc_bytes, mc_sessions, mc_starts;
static double mc_started, mc_sec_at, mc_first_data;
static mic_meter mc_msec, mc_msess, mc_mall;
static FILE *mc_file; static double mc_file_secs;
static char mc_runs[500];
/* 13.2.1: run 039: the phone listens in windows of about 5 s and opens the next at once; starting
 * arecord for each window lost its first 0.2-0.3 s. The capture now runs from the first window to the
 * end of the run; between windows the last MC_PRE samples are kept and sent first in the next one. */
#define MC_PRE 14400   /* 0.3 s at 48 kHz */
static int16_t mc_ring[MC_PRE]; static size_t mc_ring_pos, mc_ring_n;
static mic_dc mc_dc;

static void mc_setup(void)
{
    char buf[sizeof opt.mic_dev], *t, *sv = NULL;
    snprintf(buf, sizeof buf, "%s", opt.mic_dev);
    for (t = strtok_r(buf, ", ", &sv); t && mc_ndev < MC_MAXDEV; t = strtok_r(NULL, ", ", &sv))
        snprintf(mc_devs[mc_ndev++], sizeof mc_devs[0], "%s", t);
    if (!mc_ndev) snprintf(mc_devs[mc_ndev++], sizeof mc_devs[0], "mic");
}

static void mc_kill(void)
{
    int i;
    if (mc_fd >= 0) { close(mc_fd); mc_fd = -1; }
    if (mc_pid > 0) {
        kill(mc_pid, SIGTERM);
        for (i = 0; i < 20 && kill(mc_pid, 0) == 0; i++) usleep(50000);   /* SIGCHLD ignored: reaped by the kernel */
        if (kill(mc_pid, 0) == 0) kill(mc_pid, SIGKILL);
    }
    mc_pid = -1;
}

/* the capture command for the current device, through sh (the {dev} token replaced) */
static int mc_spawn(void)
{
    char cmd[400]; const char *s = opt.mic_cmd, *tok; size_t o = 0; int pfd[2]; pid_t pid;
    while ((tok = strstr(s, "{dev}")) && o < sizeof cmd - 64) {
        o += (size_t)snprintf(cmd + o, sizeof cmd - o, "%.*s%s", (int)(tok - s), s, mc_devs[mc_dev]);
        s = tok + 5;
    }
    snprintf(cmd + o, sizeof cmd - o, "%s", s);
    if (pipe(pfd)) { lg("MIC: pipe: %s", strerror(errno)); return -1; }
    pid = fork();
    if (pid == 0) {
        int fd;
        dup2(pfd[1], 1);
        if ((fd = open(opt.mic_log[0] ? opt.mic_log : "/dev/null", O_WRONLY | O_CREAT | O_APPEND, 0644)) >= 0) { dup2(fd, 2); close(fd); }
        for (fd = 3; fd < 1024; fd++) close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) { close(pfd[0]); lg("MIC: fork: %s", strerror(errno)); return -1; }
    fcntl(pfd[0], F_SETFL, fcntl(pfd[0], F_GETFL, 0) | O_NONBLOCK);
    mc_fd = pfd[0]; mc_pid = pid; mc_starts++; mc_first_data = 0; mc_started = since();
    mc_have = 0; mc_has_odd = 0;
    lg("MIC: capture %lld from %s: %s (pid %d)", mc_starts, mc_devs[mc_dev], cmd, (int)pid);
    return 0;
}

/* the capture brought nothing or ended: the next device, a few times per data session */
static void mc_next_device(const char *why)
{
    lg("MIC: capture from %s %s", mc_devs[mc_dev], why);
    mc_kill();
    if (!mc_on) return;
    if (++mc_dev_tries > 2 * mc_ndev) { lg("MIC: no capture device works; the phone hears nothing this session"); return; }
    mc_dev = (mc_dev + 1) % mc_ndev;
    mc_spawn();
}

static void mc_level_line(int force)
{
    if (!mc_msec.n) return;
    if (force || mc_logged < 120 || mc_logged % 10 == 0)
        lg("MIC level %s: rms %d.%d dB, peak %d.%d dB; %lld frame(s) sent, %lld send error(s)", mc_devs[mc_dev],
           mic_meter_rms_db10(&mc_msec) / 10, abs(mic_meter_rms_db10(&mc_msec) % 10),
           mic_meter_peak_db10(&mc_msec) / 10, abs(mic_meter_peak_db10(&mc_msec) % 10), mc_sent, mc_send_err);
    mc_logged++;
    memset(&mc_msec, 0, sizeof mc_msec);
}

static void mc_frame(void)
{
    uint8_t aac[2048], pkt[2100], iv[16]; int n; size_t pn;
    mic_meter_add(&mc_msec, mc_pcm, MIC_FRAME); mic_meter_add(&mc_msess, mc_pcm, MIC_FRAME); mic_meter_add(&mc_mall, mc_pcm, MIC_FRAME);
    mic_mono_to_stereo(mc_pcm, MIC_FRAME, mc_pcm);
    mc_frames++;
    n = mic_enc_frame(mc_enc, mc_pcm, aac, sizeof aac);
    if (n < 0 || (n > 0 && !mic_adts_ok(aac, (size_t)n))) { if (mc_enc_err++ < 5) lg("MIC: encoder error (%d)", n); return; }
    if (n > 0) {
        struct sockaddr_in to;
        uint32_t ts = mic_rtp_ts(mc_origin_us, mc_offset_us, mc_samples);
        if (urandom_fn(NULL, iv, sizeof iv)) memset(iv, 0x5a, sizeof iv);
        pn = mic_packet(auth.key, iv, mc_seq, ts, MIC_SSRC, aac, (size_t)n, pkt, sizeof pkt);
        memset(&to, 0, sizeof to); to.sin_family = AF_INET; to.sin_port = htons((uint16_t)mc_port);
        inet_pton(AF_INET, phone_ip, &to.sin_addr);
        if (!pn || au_us < 0 || sendto(au_us, pkt, pn, MSG_DONTWAIT, (struct sockaddr *)&to, sizeof to) != (ssize_t)pn) {
            if (mc_send_err++ < 5) lg("MIC: send to %s:%u: %s", phone_ip, mc_port, !pn ? "packet too big" : au_us < 0 ? "no audio socket" : strerror(errno));
        } else { mc_sent++; mc_bytes += (long long)pn; }
        if (mc_sent == 1) lg("MIC: first packet: %zu bytes, seq %u, ts %u, SSRC %u, AAC %d bytes", pn, mc_seq, ts, MIC_SSRC, n);
        mc_seq++;
        if (mc_file && mc_file_secs < opt.mic_out_seconds) { fwrite(aac, 1, (size_t)n, mc_file); mc_file_secs += MIC_FRAME / 48000.0; }
    }
    mc_samples += MIC_FRAME;
}

/* 13.2.1: one captured sample, DC removed: into the frame being sent, or (between windows) the ring */
static void mc_sample(int16_t x)
{
    x = mic_dc_block(&mc_dc, x);
    if (!mc_on || !mc_enc) {
        mc_ring[mc_ring_pos] = x; mc_ring_pos = (mc_ring_pos + 1) % MC_PRE;
        if (mc_ring_n < MC_PRE) mc_ring_n++;
        return;
    }
    mc_pcm[mc_have++] = x;
    if (mc_have == MIC_FRAME) { mc_frame(); mc_have = 0; }
}

/* what the capture printed: whole mono frames to the encoder */
static void mc_read(void)
{
    uint8_t b[16384]; int k;
    for (k = 0; k < 8 && mc_fd >= 0; k++) {
        ssize_t n = read(mc_fd, b, sizeof b), i = 0;
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n <= 0) { mc_next_device(n < 0 ? "failed" : "ended (see mic.log)"); return; }
        if (!mc_first_data) {
            mc_first_data = since();
            if (mc_on && !mc_origin_us) mc_origin_us = (long long)(since() * 1e6);
            lg("MIC: first capture data from %s after %.2f s", mc_devs[mc_dev], mc_first_data - mc_started);
        }
        if (mc_has_odd) { mc_sample((int16_t)(mc_odd | b[0] << 8)); mc_has_odd = 0; i = 1; }
        for (; i + 1 < n; i += 2) mc_sample((int16_t)(b[i] | b[i + 1] << 8));
        if (i < n) { mc_odd = b[i]; mc_has_odd = 1; }
    }
}

/* called every loop turn: the level line, and a capture that never brings data */
static void mc_tick(void)
{
    if (mc_on && since() - mc_sec_at >= 1.0) { mc_sec_at = since(); mc_level_line(0); }
    if (mc_on && mc_fd >= 0 && !mc_first_data && since() - mc_started > 2.0) mc_next_device("brought no data in 2 s");
}

static void mc_stop(const char *why)
{
    char one[160]; int peak;
    if (!mc_on) return;
    mc_level_line(1);
    mc_on = 0; mc_have = 0; mc_ring_n = 0;   /* 13.2.1: the capture goes on (mc_end stops it) */
    peak = mic_meter_peak_db10(&mc_msess);
    if (peak > mc_dev_peak[mc_dev]) mc_dev_peak[mc_dev] = peak;
    snprintf(one, sizeof one, "%s%s %.1f s, %lld frame(s) sent, rms %d dB peak %d dB", mc_runs[0] ? "; " : "", mc_devs[mc_dev],
             since() - mc_started, mc_sent, mic_meter_rms_db10(&mc_msess) / 10, peak / 10);
    if (strlen(mc_runs) + strlen(one) < sizeof mc_runs) strcat(mc_runs, one);
    lg("MIC OFF (%s): %s", why, one + (one[0] == ';' ? 2 : 0));
    if (mc_enc) { mic_enc_close(mc_enc); mc_enc = NULL; }
    if (mc_file) fflush(mc_file);
    /* a whole session below -70 dBFS: the next session starts on the next device */
    if (mc_msess.n > 48000 && peak < -700 && mc_ndev > 1) {
        lg("MIC: %s stayed silent (peak %d dB): the next data session uses %s", mc_devs[mc_dev], peak / 10, mc_devs[(mc_dev + 1) % mc_ndev]);
        mc_dev = (mc_dev + 1) % mc_ndev;
        mc_kill();   /* the next window starts a capture on that device */
    }
}

/* 13.2.1: the run ends, or the phone / stick is gone: the window and the capture both */
static void mc_end(const char *why)
{
    mc_stop(why);
    mc_kill();
}

static void mc_start(unsigned port)
{
    char err[120];
    if (mc_on) mc_stop("a new data session");
    if (!mc_ndev) mc_setup();
    mc_port = port; mc_on = 1; mc_sessions++; mc_dev_tries = 0; mc_logged = 0;
    memset(&mc_msec, 0, sizeof mc_msec); memset(&mc_msess, 0, sizeof mc_msess);
    mc_samples = 0; mc_origin_us = 0; mc_sec_at = since(); mc_have = 0;
    /* the phone's clock: ours + offset (its time sync; 0 = ours if it sent none) */
    mc_offset_us = dm.peer_time_set ? dm.peer_time_us - dm.peer_time_at_ms * 1000 : 0;
    if (!(mc_enc = mic_enc_open(opt.mic_bitrate, err, sizeof err))) { lg("MIC: %s: nothing sent", err); return; }
    if (opt.mic_out[0] && !mc_file && !(mc_file = fopen(opt.mic_out, "ab"))) lg("MIC: %s: %s", opt.mic_out, strerror(errno));
    lg("MIC ON: session %lld, to %s:%u, AAC %d bit/s 48 kHz stereo, clock offset %lld us%s", mc_sessions, phone_ip, port,
       opt.mic_bitrate, mc_offset_us, dm.peer_time_set ? "" : " (no time sync: our clock)");
    if (mc_fd < 0) { mc_ring_n = 0; mc_spawn(); return; }
    {   /* 13.2.1: the capture is running: the last 0.3 s first, the clock starting with it */
        size_t k, n = mc_ring_n, start = (mc_ring_pos + MC_PRE - n) % MC_PRE;
        mc_origin_us = (long long)(since() * 1e6) - (long long)n * 1000000 / 48000;
        lg("MIC: capture from %s already running: %.2f s sent from before the window", mc_devs[mc_dev], n / 48000.0);
        mc_ring_n = 0;
        for (k = 0; k < n; k++) { mc_pcm[mc_have++] = mc_ring[(start + k) % MC_PRE]; if (mc_have == MIC_FRAME) { mc_frame(); mc_have = 0; } }
    }
}

static void dm_mic_cb(void *ctx, int event, unsigned port)
{
    (void)ctx;
    if (event == 1) mc_start(port);
    else mc_stop("the phone stopped listening");
}

static char stage_view[300], stage_audio[700], stage_keys[200], stage_play[1000], stage_mic[700], stage_nav[300];

static void au_summary(char *out, size_t cap)
{
    char ss[300] = ""; size_t o = 0; int i;
    for (i = 0; i < au_nssrc; i++)
        o += (size_t)snprintf(ss + o, sizeof ss - o, "%s0x%08x bus %d x%lld", i ? ", " : "", au_ssrc[i], (int)(au_ssrc[i] & 0xffff) - 1000, au_ssrc_n[i]);
    if (!dm.audio_triggers)
        snprintf(out, cap, "AUDIO none: speaker %s, the phone never asked to play (%d focus message(s))",
                 dm.speaker_announced ? "declared" : "not declared", dm.audio_focus);
    else
        snprintf(out, cap, "AUDIO %s: %d trigger(s), SETUP %s %d/%d accepted, %d focus message(s); UDP %lld datagrams %lld bytes, TCP %lld bytes; "
                 "RTP %lld (%s), unrecognised %lld; streams: %s; %lld AAC bytes recorded",
                 au_rtp ? "RECEIVED" : "NO_DATA", dm.audio_triggers, dm.c.audio_udp ? "UDP" : "TCP", dm.audio_setup_ok, dm.audio_setups,
                 dm.audio_focus, au_udp, au_udp_bytes, au_tcp_bytes, au_rtp, au_framing[0] ? au_framing : "-", au_unknown,
                 ss[0] ? ss : "none", au_adts_bytes);
}

static void hs_send_cb(void *ctx, int ch, const uint8_t *b, size_t n)
{
    int fd = ch == HS_CH_CONTROL ? hs_fd : ch == HS_CH_VIDEO ? hv_fd : hr_fd;
    (void)ctx;
    if (fd >= 0 && write_all(fd, b, n)) lg("hisight: send: %s", strerror(errno));
}
static void hs_connect_cb(void *ctx, int ch, int port) { (void)ctx; if (ch == HS_CH_VIDEO) hs_want_video = port; else hs_want_remote = port; }
static void hs_neg_cb(void *ctx, int w, int h, int fps)
{
    (void)ctx; hs_w = w; hs_h = h; hs_fps = fps;
    lg("HISIGHT NEGOTIATED: H.264 %dx%d at %d fps", w, h, fps);
}
static void hs_play_cb(void *ctx) { (void)ctx; hs_play_ok = 1; lg("hisight: PLAY accepted, waiting for video"); }
static void hs_ended_cb(void *ctx, int r) { (void)ctx; hs_end_reason = r; lg("hisight: session ended (%s)", hs_reason(r)); }
static void hs_note_cb(void *ctx, const char *t) { (void)ctx; lg("hisight: %s", t); }

static void hs_frame_cb(void *ctx, const hs_frame *f)
{
    int t[32], k = hs_nal_types(f->es, f->len, t, 32), i, key = 0, sps = 0, pps = 0; char nal[100] = ""; size_t o = 0;
    (void)ctx;
    for (i = 0; i < k && i < 32; i++) {
        if (t[i] == 5) key = 1;
        if (t[i] == 7) sps = 1;
        if (t[i] == 8) pps = 1;
        if (o < sizeof nal - 4) o += (size_t)snprintf(nal + o, sizeof nal - o, "%s%d", i ? "," : "", t[i]);
    }
    hs_keyframes += key; hs_sps += sps; hs_pps += pps;
    hs_last_frame = since();
    if (!hs_first_frame) {
        char zh[96], en[96];
        hs_first_frame = since();
        hs_stop_rec = hs_first_frame + opt.hs_seconds;
        lg("HISIGHT VIDEO: first frame %zu bytes, NAL types %s; recording %d s", f->len, nal, opt.hs_seconds);
        if (opt.keys && opt.view[0]) {   /* 11: said now, the GUI is hidden during the live view */
            snprintf(zh, sizeof zh, "收到投屏画面，录制 %d 秒\n之后 %d 秒可用旋钮操作手机", opt.hs_seconds, opt.view_seconds);
            snprintf(en, sizeof en, "Projection video: recording %d s,\nthen %d s of knob control", opt.hs_seconds, opt.view_seconds);
        } else {
            snprintf(zh, sizeof zh, "收到投屏画面\n正在录制 %d 秒", opt.hs_seconds);
            snprintf(en, sizeof en, "Projection video arriving\nRecording %d s", opt.hs_seconds);
        }
        say(zh, en);
    }
    if (f->gap) { hs_gap_frames++; lg("hisight: %d sequence jump(s) before frame %lld (frames lost)", f->gap, hv.frames); }
    if (hv.frames <= 5 || (key && hs_keyframes <= 3))
        lg("hisight: frame %lld: %zu bytes, NAL %s, pts %u, rtp seq %d-%d", hv.frames, f->len, nal, (unsigned)f->pts90k, f->first_seq, f->last_seq);
    else if (hv.frames % 150 == 0)
        lg("hisight: %lld frames, %lld key, %lld bytes received", hv.frames, hs_keyframes, hv.bytes);
    if (view_fd >= 0) view_feed(f, key);
    if (hs_file && !hs_full && (since() < hs_stop_rec || (opt.record_live && view_tried))) {   /* 12.1: also while shown */
        if (hs_bytes_out + (long long)f->len > (long long)opt.hs_max_mb * 1024 * 1024) {
            hs_full = 1; lg("hisight: video file reached %d MB, not writing more", opt.hs_max_mb);
        } else if (fwrite(f->es, 1, f->len, hs_file) != f->len) {
            hs_full = 1; lg("hisight: writing the video file failed: %s", strerror(errno));
        } else hs_bytes_out += (long long)f->len;
        if (since() - hs_last_vsync >= 1.0) { fflush(hs_file); fsync(fileno(hs_file)); hs_last_vsync = since(); }
    }
}

static void hs_close_all(void)
{
    if (hs_fd >= 0) { close(hs_fd); hs_fd = -1; }
    if (hv_fd >= 0) { close(hv_fd); hv_fd = -1; }
    if (hr_fd >= 0) { close(hr_fd); hr_fd = -1; }
    if (hs_file) { fflush(hs_file); fsync(fileno(hs_file)); fclose(hs_file); hs_file = NULL; }
}

static void hs_error(const char *what, const char *err)
{
    if (!hs_fail[0]) snprintf(hs_fail, sizeof hs_fail, "%s: %s", what, err);
    lg("hisight: %s: %s", what, err);
}

static void hs_begin(void)
{
    hs_config c; hs_io io = { hs_send_cb, hs_connect_cb, hs_neg_cb, hs_play_cb, hs_ended_cb, hs_note_cb, NULL }; char why[160];
    hs_on = 1;
    lg("hisight: connecting to the phone's projection port %s:%d", phone_ip, dm.display_port);
    hs_fd = connect_phone(phone_ip, dm.display_port, 5000, why, sizeof why);
    if (hs_fd < 0) { hs_connect_failed = 1; hs_error("projection port", why); return; }
    lg("hisight: control connection up");
    memset(&c, 0, sizeof c);
    c.screen_w = c.video_w = opt.width; c.screen_h = c.video_h = opt.height;
    c.fps = opt.fps; c.dpi = opt.dpi; c.gop = opt.fps; c.bitrate = opt.hs_bitrate; c.device_type = 4;
    c.keys = opt.keys && opt.view[0];   /* 11: key events (from the knob) during the live view */
    if (hs_init(&hs, &c, auth.key, urandom_fn, NULL, &io)) { hs_error("setup", "out of memory"); hs_close_all(); return; }
    hs_video_init(&hv, auth.key, hs_frame_cb, NULL);
    if (opt.video_out[0] && !(hs_file = fopen(opt.video_out, "wb"))) lg("hisight: video file %s: %s", opt.video_out, strerror(errno));
    say("正在连接投屏", "Connecting to screen projection");
    hs_start(&hs);
}

/* after any HiSight event: connections the SETUP answer asked for, the end */
static void hs_after(double *stop_at)
{
    char why[160];
    if (!hs_on) return;
    if (hs_want_video) {
        int port = hs_want_video; hs_want_video = 0;
        hv_fd = connect_phone(phone_ip, port, 5000, why, sizeof why);
        if (hv_fd < 0) { hs_error("video port", why); hs_shutdown(&hs); }
        else { lg("hisight: video connection to %s:%d up", phone_ip, port); hs_video_connected(&hs); }
    }
    if (hs_want_remote && !hs.ended) {
        int port = hs_want_remote; hs_want_remote = 0;
        hr_fd = connect_phone(phone_ip, port, 5000, why, sizeof why);
        if (hr_fd < 0) { hs_error("input port", why); hs_shutdown(&hs); }
        else {
            lg("hisight: input connection to %s:%d up (%s)", phone_ip, port,
               opt.keys && opt.view[0] ? "the knob goes on it during the live view" : "nothing is sent on it");
            hs_remote_connected(&hs);
        }
    }
    if (hs_first_frame && !hs.ended && since() >= hs_stop_rec) {
        if (opt.view[0] && !view_tried) {
            char zh[96], en[96];
            view_tried = 1;
            if (hs_file && !opt.record_live) { fflush(hs_file); fsync(fileno(hs_file)); fclose(hs_file); hs_file = NULL; }
            lg("hisight: %d s recorded (%s); live view next", opt.hs_seconds, opt.record_live ? "recording on through the live view" : "video file closed");
            view_w = hs_w ? hs_w : opt.width; view_h = hs_h ? hs_h : opt.height; view_fps = hs_fps ? hs_fps : opt.fps;
            if (cam_on) {   /* 14.12: reversing: the session starts hidden, HiCar comes when the camera goes */
                view_until = opt.view_seconds > 0 ? since() + opt.view_seconds + 3 : 1e12;
                view_hidden = 1; view_hides++; view_hidden_by_camera = 1; view_hidden_by_phone = 0;
                lg("VIEW: hidden by the reverse camera (%lld): HiCar's picture waits for the camera to go, its sound plays", view_hides);
                ap_live(1);
                knob_watch();
            } else if (view_start(view_w, view_h, view_fps) == 0) {
                view_until = opt.view_seconds > 0 ? since() + opt.view_seconds + 3 : 1e12;   /* 14: 0 = until the phone goes */
                if (opt.view_seconds > 0) {
                    snprintf(zh, sizeof zh, "实时显示投屏 %d 秒", opt.view_seconds);
                    snprintf(en, sizeof en, "Showing the projection live for %d s", opt.view_seconds);
                    say(zh, en);
                }
                knob_open();   /* 11: the knob drives the phone while it is shown */
                ap_live(1);    /* 12: and its sound plays */
            }
        }
        if (view_pid >= 0 && (kill(view_pid, 0) != 0 || since() >= view_until)) { view_hidden = 0; view_stop(); }   /* it ended, or time is up */
        if (view_pid < 0 && !view_hidden) {
            lg("hisight: ending the projection (TEARDOWN)");
            hs_shutdown(&hs);
        }
    }
    if (hs_first_frame && !hs.ended) {
        double need = (view_pid >= 0 || view_hidden ? view_until : hs_stop_rec) + 3;
        if (*stop_at < need) *stop_at = need;
    }
    if (hs.ended && (hs_fd >= 0 || hv_fd >= 0 || hr_fd >= 0)) {
        hs_close_all();
        if (*stop_at > since() + 3) *stop_at = since() + 3;
    }
}

/* 13.1: the phone or the stick went away during the session. The user (runs 035 / 036): pulling the
 * phone, the stick or both left the last HiCar picture frozen on the screen with the unit's own GUI
 * hidden (fb0 global alpha 0) and the unit never came back by itself: the run only noticed the phone
 * through the DMSDP keep-alive (10 s), and the live view then kept it going for its 300 s anyway.
 * Checked every 0.5 s: the phone's network interface, the keep-alive, and the run's log folder on
 * the stick; any of them gone ends the live view, the sound and the microphone at once (the viewer
 * gets SIGTERM and gives the GUI back) and ends the run. */
static char lost_why[120];

static void lost_check(double *stop_at)
{
    static double next;
    char dir[PATH_MAX], *sl;
    if (lost_why[0] || since() < next) return;
    next = since() + 0.5;
    if (!hs_on && view_pid < 0 && !mc_on) return;   /* nothing on screen or on the air */
    if (phone_if[0] && !if_nametoindex(phone_if)) snprintf(lost_why, sizeof lost_why, "the phone's interface %s is gone (unplugged)", phone_if);
    else if (dm_on && dm.keepalive_timeout) snprintf(lost_why, sizeof lost_why, "the phone stopped answering (DMSDP keep-alive)");
    else if (opt.log[0]) {
        snprintf(dir, sizeof dir, "%s", opt.log);
        if ((sl = strrchr(dir, '/')) && sl != dir) { *sl = 0; if (access(dir, F_OK)) snprintf(lost_why, sizeof lost_why, "the stick is gone (%s)", dir); }
    }
    if (!lost_why[0]) return;
    lg("LOST: %s: the live view, the sound and the microphone end now, the unit's screen comes back", lost_why);
    view_fast = 1;
    mc_end("the phone or the stick is gone");
    if (view_pid >= 0) view_stop();
    else knob_close(), ap_live(0);
    if (hs_on && !hs.ended) hs_shutdown(&hs);
    if (hs_on) hs_close_all();
    *stop_at = since();
}

/* after any DMSDP event: what it means for the run's end */
static void dm_check(sess_state *st, double *stop_at)
{
    if (!dm_on) return;
    if (dm.display_port && !st->display_said) {
        st->display_said = 1;
        say("已到投屏前一步\n（手机给出了投屏端口）", "Device session OK\nThe phone offered screen projection");
        if (opt.hisight && !hs_on) {
            hs_begin();
            *stop_at = since() + (hs_connect_failed ? 3 : opt.hs_wait);
        } else if (*stop_at > since() + opt.after_dmsdp || *stop_at < since() + opt.after_dmsdp) *stop_at = since() + opt.after_dmsdp;
    }
    if ((dm.failed || dm.keepalive_timeout) && *stop_at > since() + 3) *stop_at = since() + 3;
}

static void handle_frame(int fd, const nb_identity *id, const nb_frame *f, sess_state *st)
{
    lg("rx frame type %u flag %u flaglen %zu payload %zu", f->type, f->flag, f->flaglen, f->plen);
    if (f->flag & 1) {
        st->encrypted_rx++;
        lg_hex("  encrypted payload", f->payload, f->plen);
        return;
    }
    lg_hex("  payload", f->payload, f->plen);
    if (f->type == 0) {
        uint8_t rs[512]; nb_buf r; nb_cm_info info; size_t pos = 0; nb_item it;
        while (nb_tlv_next(f->payload, f->plen, &pos, &it) == 1) {
            char what[32];
            snprintf(what, sizeof what, "  tlv %u", it.tag);
            if (it.tag == 3 || it.tag == 8 || it.tag == 16) lg_text(what, it.v, it.n);
            else lg_hex(what, it.v, it.n);
        }
        nb_buf_init(&r, rs, sizeof rs);
        if (nb_cm_answer(f->payload, f->plen, id, opt.decline, &r, &info)) { lg("  malformed channel-management payload"); return; }
        if (info.enc_request >= 0) {
            st->enc_request = info.enc_request;
            lg("  phone encryption request (tag 5) = %ld; answering tag 6 = %ld", info.enc_request,
               opt.decline ? 0L : info.enc_request);
        }
        if (info.version >= 0) lg("  phone channel-management version %ld", info.version);
        if (r.len) { send_frame(fd, 0, rs, r.len); st->handshake = 1; }
    } else if (f->type == 2 || f->type == 4) {
        size_t pos = 0; nb_item it;
        while (nb_tlv_next(f->payload, f->plen, &pos, &it) == 1) {
            nb_sock_req q;
            if (it.tag != 3 || nb_sock_parse(it.v, it.n, &q)) { lg("  layer %u command %u (%zu bytes)", f->type, it.tag, it.n); continue; }
            st->requests++;
            lg("  socket request: channel %u business %u tag \"%.*s\" protocol %u%s", q.channel, q.business,
               (int)q.taglen, (const char *)q.tag, q.protocol, q.has_uuid ? " uuid" : "");
            if (q.business == NB_BUSINESS_AUTH) st->plaintext_auth = 1;
            else if (q.business == NB_BUSINESS_DMSDP) st->dmsdp_requests++;
            else st->other_requests++;
            {
                uint8_t ps[256]; nb_buf p;
                int accept_auth = opt.pair && q.business == NB_BUSINESS_AUTH && (q.protocol & 1) && auth_ls >= 0 &&
                                  st->auth_status == 0 && auth_fd < 0;
                nb_buf_init(&p, ps, sizeof ps);
                int accept_dmsdp = opt.pair && opt.dmsdp && q.business == NB_BUSINESS_DMSDP && (q.protocol & 1) &&
                                   dm_ls >= 0 && st->auth_status > 0 && !(dm_on && dm.failed);
                if (accept_auth) {
                    nb_sock_accept(&q, opt.auth_port, &p);
                    if (!p.err) {
                        lg("  accepting it: auth connection on TCP %u", opt.auth_port);
                        st->auth_offered++;
                        send_frame(fd, f->type, ps, p.len);
                    }
                    continue;
                }
                if (accept_dmsdp) {
                    nb_sock_accept(&q, opt.dmsdp_port, &p);
                    if (!p.err) {
                        lg("  accepting it: DMSDP (business 20) on TCP %u", opt.dmsdp_port);
                        if (!dm_on) dm_start();
                        st->dmsdp_offered++;
                        send_frame(fd, f->type, ps, p.len);
                    }
                    continue;
                }
                nb_sock_reject(&q, &p);
                if (p.err) continue;
                if (!opt.pair) lg("  rejecting it (pairing is switched off: pair=0)");
                else if (q.business == NB_BUSINESS_DMSDP)
                    lg("  rejecting it: business 20 (DMSDP) %s", !opt.dmsdp ? "is switched off (dmsdp=0)" :
                       st->auth_status <= 0 ? "before authentication" : !(q.protocol & 1) ? "without TCP" :
                       "after the DMSDP session failed");
                else if (q.business == NB_BUSINESS_AUTH)
                    lg("  rejecting it (%s)", !(q.protocol & 1) ? "no TCP in the requested protocols" :
                       st->auth_status ? "authentication already finished in this run" : "an auth connection is open");
                else lg("  rejecting it (unknown business)");
                send_frame(fd, f->type, ps, p.len);
            }
        }
    }
}

/* frame log on the phone's interface (defined further down) */
static int pkt_fd;
static char sniff_if[32];
static void sniff_read(const char *ifname);
static void sniff_close(void);

#define MAX_CTL 3

/* Send the connectId that opens a control connection. */
static void send_connect_id(int fd)
{
    uint8_t cid[9]; unsigned v; int fdr;   /* 8f 86 + 6 digits (+ snprintf's NUL, not sent) */
    fdr = open("/dev/urandom", O_RDONLY);
    if (fdr < 0 || read(fdr, &v, sizeof v) != sizeof v) v = (unsigned)time(NULL);
    if (fdr >= 0) close(fdr);
    v = 100000 + v % 900000;
    cid[0] = 0x8f; cid[1] = 0x86;
    snprintf((char *)cid + 2, 7, "%06u", v);
    lg("control connection: sending connectId %06u", v);
    send_frame(fd, 0, cid, 8);
}

/* The control connection(s); returns when they are all closed or the session time is up.
 * Probe 9.1: the listener stays open, so a second control connection the phone opens during
 * the session (car run 013 went quiet after authentication) is accepted and answered like the
 * first; the frame log on the phone's interface keeps running (known connections summarised).
 * Closes every control connection it was given or accepted. */
static void run_session(int ls, int fd0, const nb_identity *id, double until, sess_state *st)
{
    static uint8_t buf[MAX_CTL][NB_MAX_PAYLOAD * 2 + 512];
    size_t have[MAX_CTL] = { 0 };
    int cfd[MAX_CTL], nc = 1, i;
    double stop_at = until;

    for (i = 0; i < MAX_CTL; i++) cfd[i] = -1;
    cfd[0] = fd0;
    st->ctl_conns++;
    send_connect_id(fd0);

    /* The control connections, plus (probe 8) the auth listener and the auth connection,
     * plus (probe 9) DMSDP. The run goes on while any connection is open and the time is not up. */
    for (;;) {
        struct pollfd p[18 + MAX_CTL]; int np = 0, il = -1, ia = -1, idl = -1, id_ = -1, icl = -1, icd = -1, ils = -1, ipk = -1, r;
        int ihs = -1, ihv = -1, ihr = -1, ial = -1, iau = -1, iat = -1, ikb = -1, imc = -1, ibt = -1;
        int ic[MAX_CTL], open_ctl = 0;
        for (i = 0; i < nc; i++) if (cfd[i] >= 0) open_ctl++;
        if (stop_flag || since() >= stop_at || !(open_ctl || auth_fd >= 0 || dm_fd >= 0 || dmc_fd >= 0 || hs_fd >= 0 || hv_fd >= 0)) break;
        if (phone_if[0]) keep_addr(phone_if);   /* the unit's DHCP client may replace it at any time */
#define ADD(var, f) do { var = np; p[np].fd = (f); p[np].events = POLLIN; p[np++].revents = 0; } while (0)
        for (i = 0; i < MAX_CTL; i++) ic[i] = -1;   /* a connection accepted below has no poll entry yet */
        for (i = 0; i < nc; i++) if (cfd[i] >= 0) ADD(ic[i], cfd[i]);
        if (ls >= 0 && nc < MAX_CTL) ADD(ils, ls);
        if (pkt_fd >= 0) ADD(ipk, pkt_fd);
        if (st->auth_offered && auth_fd < 0 && !st->auth_status && auth_ls >= 0) ADD(il, auth_ls);
        if (auth_fd >= 0) ADD(ia, auth_fd);
        if (dm_on && dm_fd < 0 && dm_ls >= 0) ADD(idl, dm_ls);
        if (dm_fd >= 0) ADD(id_, dm_fd);
        if (dm_on && dmc_fd < 0 && dmc_ls >= 0 && dm.negotiations && !dm.failed) ADD(icl, dmc_ls);
        if (dmc_fd >= 0) ADD(icd, dmc_fd);
        if (hs_fd >= 0) ADD(ihs, hs_fd);
        if (hv_fd >= 0) ADD(ihv, hv_fd);
        if (hr_fd >= 0) ADD(ihr, hr_fd);
        if (au_us >= 0) ADD(iau, au_us);
        if (au_ls >= 0 && au_fd < 0) ADD(ial, au_ls);
        if (au_fd >= 0) ADD(iat, au_fd);
        if (kb_fd >= 0) ADD(ikb, kb_fd);
        if (mc_fd >= 0) ADD(imc, mc_fd);
        button_open();   /* 14.7 */
        if (bt_ls >= 0) ADD(ibt, bt_ls);
#undef ADD
        r = poll(p, (nfds_t)np, 200);
        if (r < 0 && errno != EINTR) break;
        if (dm_on) {
            dm_tick(&dm, now_ms());
            if (opt.nav_hud && dmc_fd >= 0) nav517_tick(&dm,now_ms());
            dm_check(st, &stop_at);
        }
        if (dm_on) {   /* 14.6: a new call or 小艺 coming on brings HiCar back while it is hidden */
            static int last_call, last_voice;
            if (view_hidden && opt.home_hold_ms > 0) {
                if (dm.call_state == 1 && last_call != 1) { lg("VIEW: the phone rings while HiCar is hidden"); view_show("an incoming call"); }
                else if (dm.voice_state && !last_voice) { lg("VIEW: 小艺 is on while HiCar is hidden"); view_show("the voice assistant"); }
            }
            last_call = dm.call_state; last_voice = dm.voice_state;
        }
        if (dm_on && dm.return_to_car != rtc_seen) {   /* 14.2: the car icon in HiCar: back to the unit's screen */
            rtc_seen = dm.return_to_car;
            if (view_pid >= 0 && !view_hidden && opt.home_hold_ms > 0) view_hide("the car icon in HiCar");
            else lg("RETURN TO CAR: %s", view_hidden ? "HiCar is hidden already" : opt.home_hold_ms > 0 ? "nothing shown yet" : "home_hold_ms 0: ignored (probe stick)");
        }
        mc_tick();   /* 13 */
        if (opt.split_audio) prompt_tick();
        lost_check(&stop_at);   /* 13.1 */
        if (lost_why[0] && since() >= stop_at) break;
        if (hs_on) hs_after(&stop_at);   /* the recording time */
        if (r <= 0) continue;
        if (ibt >= 0 && (p[ibt].revents & POLLIN)) button_serve();   /* 14.7 */
        if (ipk >= 0) {
            if (p[ipk].revents & (POLLERR | POLLHUP | POLLNVAL)) sniff_close();
            else if (p[ipk].revents & POLLIN) { int k; for (k = 0; k < 64 && pkt_fd >= 0; k++) { struct pollfd q = { pkt_fd, POLLIN, 0 }; if (poll(&q, 1, 0) <= 0) break; sniff_read(sniff_if); } }
        }
        if (ils >= 0 && (p[ils].revents & POLLIN)) {
            struct sockaddr_in peer; socklen_t pl = sizeof peer; char ip[32];
            int nfd = accept(ls, (struct sockaddr *)&peer, &pl);
            if (nfd >= 0) {
                inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
                lg("phone opened another control connection from %s:%u (%d open, auth %s)", ip, ntohs(peer.sin_port),
                   open_ctl, st->auth_status > 0 ? "done" : st->auth_status < 0 ? "failed" : "not done");
                cfd[nc] = nfd; have[nc] = 0; nc++;
                st->ctl_conns++;
                send_connect_id(nfd);
            }
        }
        if (il >= 0 && (p[il].revents & POLLIN)) auth_accept(st);
        if (ia >= 0 && (p[ia].revents & (POLLIN | POLLHUP | POLLERR))) auth_read(st, &stop_at);
        if (idl >= 0 && (p[idl].revents & POLLIN) && (dm_fd = accept_one(dm_ls, "DMSDP business-20")) >= 0) st->dm_conns++;
        if (id_ >= 0 && (p[id_].revents & (POLLIN | POLLHUP | POLLERR))) {
            static uint8_t b[2048]; ssize_t n = recv(dm_fd, b, sizeof b, 0);
            if (n > 0) dm_session_feed(&dm, b, (size_t)n);
            else if (n == 0 || errno != EINTR) { lg("DMSDP business-20 connection closed by the phone"); close(dm_fd); dm_fd = -1; }
        }
        if (icl >= 0 && (p[icl].revents & POLLIN) && (dmc_fd = accept_one(dmc_ls, "DMSDP control")) >= 0) {
            st->dmc_conns++;
            dm_control_connected(&dm, now_ms());
        }
        if (icd >= 0 && (p[icd].revents & (POLLIN | POLLHUP | POLLERR))) {
            static uint8_t b[16384]; ssize_t n = recv(dmc_fd, b, sizeof b, 0);
            if (n > 0) dm_control_feed(&dm, b, (size_t)n, now_ms());
            else if (n == 0 || errno != EINTR) { nav517_close(); dm_control_closed(&dm); close(dmc_fd); dmc_fd = -1; }
        }
        if (ihs >= 0 && (p[ihs].revents & (POLLIN | POLLHUP | POLLERR))) {
            static uint8_t b[16384]; ssize_t n = recv(hs_fd, b, sizeof b, 0);
            if (n > 0) {
                if (hs_feed_control(&hs, b, (size_t)n, time(NULL))) { hs_error("control", hs.err); hs_shutdown(&hs); }
            } else if (n == 0 || errno != EINTR) {
                lg("hisight: the phone closed the control connection");
                if (hs_control_closed(&hs)) { hs_error("control", hs.err); hs_shutdown(&hs); }
                if (hs_fd >= 0) { close(hs_fd); hs_fd = -1; }
            }
        }
        if (ihv >= 0 && hv_fd >= 0 && (p[ihv].revents & (POLLIN | POLLHUP | POLLERR))) {
            static uint8_t b[65536]; ssize_t n = recv(hv_fd, b, sizeof b, 0);
            if (n > 0) {
                if (hs_video_feed(&hv, b, (size_t)n)) { hs_error("video", hv.err); hs_shutdown(&hs); }
            } else if (n == 0 || errno != EINTR) {
                lg("hisight: the phone closed the video connection");
                if (hs_video_finish(&hv)) lg("hisight: video ended with %s", hv.err);
                hs_video_closed(&hs);
                if (hv_fd >= 0) { close(hv_fd); hv_fd = -1; }
            }
        }
        if (ihr >= 0 && hr_fd >= 0 && (p[ihr].revents & (POLLIN | POLLHUP | POLLERR))) {
            static uint8_t b[4096]; ssize_t n = recv(hr_fd, b, sizeof b, 0);
            if (n > 0) lg("hisight: %zd unexpected byte(s) on the input connection", n);
            else if (n == 0 || errno != EINTR) {
                lg("hisight: the input connection closed");
                hs_remote_closed(&hs);
                if (hr_fd >= 0) { close(hr_fd); hr_fd = -1; }
            }
        }
        if (iau >= 0 && (p[iau].revents & POLLIN)) au_udp_read();
        if (ial >= 0 && (p[ial].revents & POLLIN) && (au_fd = accept_one(au_ls, "audio")) >= 0) lg("AUDIO: the phone connected over TCP");
        if (iat >= 0 && au_fd >= 0 && (p[iat].revents & (POLLIN | POLLHUP | POLLERR))) au_tcp_read();
        if (ikb >= 0 && kb_fd >= 0 && (p[ikb].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) knob_read();
        if (imc >= 0 && mc_fd >= 0 && (p[imc].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) mc_read();
        if (hs_on) hs_after(&stop_at);
        if (dm_on) {
            dm_check(st, &stop_at);
            if (dm.failed) {
                nav517_close();
                if (dmc_fd >= 0) { close(dmc_fd); dmc_fd = -1; }
                if (dm_fd >= 0) { close(dm_fd); dm_fd = -1; }
            }
        }
        for (i = 0; i < nc; i++) {
            ssize_t k; int fd = cfd[i];
            if (ic[i] < 0 || fd < 0 || !(p[ic[i]].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            k = recv(fd, buf[i] + have[i], sizeof buf[i] - have[i], 0);
            if (k <= 0) {
                if (k < 0 && errno == EINTR) continue;
                if (k == 0) lg("phone closed the control connection%s", nc > 1 ? (i ? " (a later one)" : " (the first one)") : "");
                else lg("recv: %s", strerror(errno));
                st->closed = 1;
                close(fd); cfd[i] = -1;   /* an auth connection may still be busy */
                continue;
            }
            have[i] += (size_t)k;
            for (;;) {
                nb_frame f; int used = nb_frame_decode(buf[i], have[i], &f);
                if (used == 0) break;
                if (used < 0) { lg_hex("undecodable input, dropping the buffer", buf[i], have[i]); have[i] = 0; break; }
                if (nc > 1) lg("control connection %d:", i + 1);
                handle_frame(fd, id, &f, st);
                memmove(buf[i], buf[i] + used, have[i] - (size_t)used);
                have[i] -= (size_t)used;
                if (st->plaintext_auth && !opt.pair && stop_at > since() + 3) stop_at = since() + 3;  /* watch a little longer */
                if (st->auth_offered && !st->auth_conns && stop_at < since() + opt.auth_wait)
                    stop_at = since() + opt.auth_wait;   /* the user may have to tap on the phone */
                if (st->dmsdp_offered && !dm.display_port && !dm.failed && stop_at < since() + opt.dmsdp_wait)
                    stop_at = since() + opt.dmsdp_wait;  /* the device session runs on after business 20 */
            }
            if (have[i] == sizeof buf[i]) { lg("input buffer full, dropping it"); have[i] = 0; }
        }
    }
    mc_end("run ending");   /* 13 */
    if (view_pid >= 0) view_stop();
    nav517_close();
    if (hs_on && !hs.ended && hs_fd >= 0) { lg("hisight: run ending, TEARDOWN"); hs_shutdown(&hs); }
    if (hs_on) hs_close_all();
    if (auth_fd >= 0) auth_close(st, since() >= stop_at ? "time is up" : "the control connection ended");
    if (dmc_fd >= 0) { lg("DMSDP control connection closed by the probe (%s)", since() >= stop_at ? "time is up" : "run ending"); close(dmc_fd); dmc_fd = -1; }
    if (dm_fd >= 0) { close(dm_fd); dm_fd = -1; }
    for (i = 0; i < nc; i++) if (cfd[i] >= 0) close(cfd[i]);
    button_close();   /* 14.7: no session, no button */
}

static int listen_on(unsigned port)
{
    struct sockaddr_in a; int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (s < 0) return -1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4)) { lg("listen %u: %s", port, strerror(errno)); close(s); return -1; }
    lg("listening on 0.0.0.0:%u", port);
    return s;
}

/* ---- what the phone sends on its USB network (read-only sniffing) -------------------
 * Car run 005 (2026-11-25): the phone sat 17 s on the CDC NCM link and never connected.
 * Whatever it does there (ARP for which address, DHCP, a TCP SYN from which source) tells
 * why, so every frame on the interface is described in the log (first 300). */
static void ip4(const uint8_t *p, char *out) { sprintf(out, "%u.%u.%u.%u", p[0], p[1], p[2], p[3]); }

/* One-line description of an Ethernet frame; sets *src4 to an IPv4 source it carries (or 0). */
static void describe_frame(const uint8_t *f, size_t n, char *out, size_t cap, uint32_t *src4)
{
    char a[16], b[16];
    unsigned type;
    *src4 = 0;
    if (n < 14) { snprintf(out, cap, "short frame (%zu bytes)", n); return; }
    type = (unsigned)f[12] << 8 | f[13];
    f += 14; n -= 14;
    if (type == 0x0806 && n >= 28) {
        unsigned op = (unsigned)f[6] << 8 | f[7];
        ip4(f + 14, a); ip4(f + 24, b);
        memcpy(src4, f + 14, 4);
        if (op == 1) snprintf(out, cap, "ARP who-has %s tell %s (%02x:%02x:%02x:%02x:%02x:%02x)", b, a,
                              f[8], f[9], f[10], f[11], f[12], f[13]);
        else snprintf(out, cap, "ARP %s is-at %02x:%02x:%02x:%02x:%02x:%02x (to %s)", a,
                      f[8], f[9], f[10], f[11], f[12], f[13], b);
    } else if (type == 0x0800 && n >= 20) {
        unsigned ihl = (f[0] & 15) * 4, proto = f[9];
        ip4(f + 12, a); ip4(f + 16, b);
        memcpy(src4, f + 12, 4);
        if ((proto == 6 || proto == 17) && n >= ihl + 4) {
            unsigned sp = (unsigned)f[ihl] << 8 | f[ihl + 1], dp = (unsigned)f[ihl + 2] << 8 | f[ihl + 3];
            if (proto == 6 && n >= ihl + 14) {
                unsigned fl = f[ihl + 13];
                snprintf(out, cap, "TCP %s:%u -> %s:%u%s%s%s%s", a, sp, b, dp, fl & 2 ? " SYN" : "",
                         fl & 16 ? " ACK" : "", fl & 1 ? " FIN" : "", fl & 4 ? " RST" : "");
            } else {
                snprintf(out, cap, "UDP %s:%u -> %s:%u%s", a, sp, b, dp,
                         (sp == 68 && dp == 67) || (sp == 67 && dp == 68) ? " (DHCP)" :
                         dp == 53 ? " (DNS)" : dp == 5353 ? " (mDNS)" : "");
            }
        } else if (proto == 1 && n >= ihl + 1) {
            snprintf(out, cap, "ICMP type %u %s -> %s", f[ihl], a, b);
        } else {
            snprintf(out, cap, "IPv4 proto %u %s -> %s", proto, a, b);
        }
    } else if (type == 0x86dd && n >= 40) {
        unsigned nh = f[6];
        if (nh == 58 && n >= 41) snprintf(out, cap, "IPv6 ICMPv6 type %u", f[40]);
        else snprintf(out, cap, "IPv6 next header %u", nh);
    } else {
        snprintf(out, cap, "ethertype %04x, %zu bytes", type, n);
    }
}

static int pkt_fd = -1, pkt_logged, pkt_known;
static uint32_t routed[8];
static int nrouted;

static void sniff_close(void)
{
    if (pkt_fd >= 0) {
        close(pkt_fd); pkt_fd = -1;
        if (pkt_known) lg("frame log on %s: %d frame(s) of the known TCP connections not shown (data / ACK only)", sniff_if, pkt_known);
        pkt_known = 0;
    }
}

static void sniff_open(const char *ifname)
{
    struct sockaddr_ll sll;
    sniff_close();
    pkt_fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (pkt_fd < 0) { lg("packet socket: %s (no frame log)", strerror(errno)); return; }
    memset(&sll, 0, sizeof sll);
    sll.sll_family = AF_PACKET; sll.sll_protocol = htons(ETH_P_ALL); sll.sll_ifindex = (int)if_nametoindex(ifname);
    if (!sll.sll_ifindex || bind(pkt_fd, (struct sockaddr *)&sll, sizeof sll)) {
        lg("packet socket on %s: %s (no frame log)", ifname, strerror(errno)); sniff_close(); return;
    }
    snprintf(sniff_if, sizeof sniff_if, "%s", ifname);
    lg("logging the frames on %s", ifname);
}

/* The phone talks from an address outside our /24: route it back through the phone's
 * interface (a host route), or the answers would go elsewhere (or rp_filter drops them). */
static void route_back(uint32_t src, const char *ifname)
{
    struct rtentry rt; struct sockaddr_in *d = (struct sockaddr_in *)&rt.rt_dst, *m = (struct sockaddr_in *)&rt.rt_genmask;
    struct in_addr ours; char a[16]; int s, i;
    inet_pton(AF_INET, opt.ip, &ours);
    if (!src || src == 0xffffffffu || (src & htonl(0xffffff00)) == (ours.s_addr & htonl(0xffffff00))) return;
    if ((ntohl(src) >> 28) == 14) return;                          /* multicast */
    if ((ntohl(src) >> 24) == 127) return;                         /* loopback (tests) */
    for (i = 0; i < nrouted; i++) if (routed[i] == src) return;
    if (nrouted < 8) routed[nrouted++] = src;
    ip4((const uint8_t *)&src, a);
    memset(&rt, 0, sizeof rt);
    d->sin_family = AF_INET; d->sin_addr.s_addr = src;
    m->sin_family = AF_INET; m->sin_addr.s_addr = 0xffffffffu;
    rt.rt_flags = RTF_UP | RTF_HOST; rt.rt_dev = (char *)ifname;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0 && ioctl(s, SIOCADDRT, &rt) == 0) lg("phone uses %s (outside our /24): host route via %s added", a, ifname);
    else lg("phone uses %s (outside our /24): host route via %s failed: %s", a, ifname, strerror(errno));
    if (s >= 0) close(s);
}

/* IPv4 TCP or UDP in an Ethernet frame: protocol, ports, TCP flags, payload offset / length. */
static int frame_l4(const uint8_t *f, size_t n, unsigned *proto, unsigned *sp, unsigned *dp, unsigned *fl,
                    size_t *off, size_t *len)
{
    unsigned ihl, tot;
    if (n < 34 || f[12] != 0x08 || f[13] != 0x00) return -1;
    ihl = (f[14] & 15) * 4; tot = (unsigned)f[16] << 8 | f[17];
    *proto = f[23];
    if (ihl < 20 || tot < ihl || 14 + (size_t)tot > n) tot = (unsigned)(n - 14);
    if ((*proto != 6 && *proto != 17) || tot < ihl + 8) return -1;
    *sp = (unsigned)f[14 + ihl] << 8 | f[15 + ihl]; *dp = (unsigned)f[16 + ihl] << 8 | f[17 + ihl];
    if (*proto == 6) {
        unsigned doff;
        if (tot < ihl + 20) return -1;
        *fl = f[14 + ihl + 13]; doff = (f[14 + ihl + 12] >> 4) * 4;
        if (doff < 20 || ihl + doff > tot) return -1;
        *off = 14 + ihl + doff; *len = tot - ihl - doff;
    } else {
        *fl = 0; *off = 14 + ihl + 8; *len = tot - ihl - 8;
    }
    return 0;
}

static int known_port(unsigned port)
{
    return port && (port == opt.port || (opt.pair && port == opt.auth_port) ||
                    (opt.dmsdp && (port == opt.dmsdp_port || port == opt.dmsdp_cport)));
}

static void sniff_read(const char *ifname)
{
    uint8_t f[2048]; char d[200];
    struct sockaddr_ll from; socklen_t fl = sizeof from;
    uint32_t src;
    ssize_t n = recvfrom(pkt_fd, f, sizeof f, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
    if (n <= 0) return;
    describe_frame(f, (size_t)n, d, sizeof d, &src);
    if (from.sll_pkttype != PACKET_OUTGOING) route_back(src, ifname);
    {
        unsigned proto, sp, dp, fl; size_t off, len;
        int l4 = frame_l4(f, (size_t)n, &proto, &sp, &dp, &fl, &off, &len) == 0;
        /* the known connections are logged by their own code: only their SYN / FIN / RST here */
        if (l4 && proto == 6 && (known_port(sp) || known_port(dp)) && !(fl & 7)) { pkt_known++; return; }
        if (pkt_logged++ < 600) {
            if (l4) lg("%s %s %s, %zu bytes", ifname, from.sll_pkttype == PACKET_OUTGOING ? "tx" : "rx", d, len);
            else lg("%s %s %s", ifname, from.sll_pkttype == PACKET_OUTGOING ? "tx" : "rx", d);
            /* other traffic holds nothing of ours (no key, no PIN): show what it says */
            if (l4 && len && !(proto == 17 && (sp == 67 || sp == 68)))
                lg_hex(proto == 6 ? "    tcp payload" : "    udp payload", f + off, len > 96 ? 96 : len);
        } else if (pkt_logged == 601) lg("(frame log stops after 600 frames)");
    }
}

/* Wait up to ms for a connection on the listening socket: the new fd, or -1. */
static int try_accept(int ls, int ms)
{
    struct pollfd p = { ls, POLLIN, 0 };
    struct sockaddr_in peer; socklen_t pl = sizeof peer; char ip[32]; int fd;
    if (poll(&p, 1, ms) <= 0) return -1;
    fd = accept(ls, (struct sockaddr *)&peer, &pl);
    if (fd < 0) return -1;
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
    lg("phone connected from %s:%u", ip, ntohs(peer.sin_port));
    return fd;
}

/* Run the control channel: first_fd (an accepted connection, or -1 to wait for
 * one), then any reconnects, and set the result. */
static void control_phase(int ls, const nb_identity *id, sess_state *st, int first_fd)
{
    double connect_until = since() + opt.wait_connect;
    int conns = 0;
    if (first_fd >= 0) {
        conns++;
        run_session(ls, first_fd, id, since() + opt.session, st);
        connect_until = ((st->plaintext_auth && !opt.pair) || st->auth_status || st->encrypted_rx) ? 0 : since() + 10;
    }
    while (!stop_flag && conns < 3) {
        struct pollfd p = { ls, POLLIN, 0 };
        double left = connect_until - since();
        int r, fd; struct sockaddr_in peer; socklen_t pl = sizeof peer; char ip[32];
        if (left <= 0) break;
        r = poll(&p, 1, (int)(left * 1000));
        if (r <= 0) { if (r < 0 && errno == EINTR) continue; break; }
        fd = accept(ls, (struct sockaddr *)&peer, &pl);
        if (fd < 0) continue;
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
        lg("phone connected from %s:%u", ip, ntohs(peer.sin_port));
        conns++;
        run_session(ls, fd, id, since() + opt.session, st);
        if ((st->plaintext_auth && !opt.pair) || st->auth_status || st->encrypted_rx) break;
        connect_until = since() + 10;   /* a reconnect, if any, comes quickly */
    }
    if (!conns) { finish("NO_CONNECT", "network up, but the phone never connected to port %u", opt.port); return; }
    if (opt.pair && opt.dmsdp && st->auth_status > 0 && st->dmsdp_offered) {
        const char *mode = st->auth_mode == HA_MODE_PIN ? "first pairing" : "trusted reconnect";
        if (dm.display_port && hs_on) {
            const char *vf = opt.video_out[0] ? strrchr(opt.video_out, '/') : NULL;
            vf = vf ? vf + 1 : (opt.video_out[0] ? opt.video_out : "(not written)");
            if (hs_connect_failed)
                finish("HISIGHT_NO_CONNECT", "%s, DMSDP ok; %s", mode, hs_fail);
            else if (hv.frames)
                finish("VIDEO_OK", "%s; HiSight H.264 %dx%d@%d: %lld frame(s) in %.1f s, %lld key frame(s), SPS %s, PPS %s, "
                       "%lld bytes to %s%s%s%s", mode, hs_w, hs_h, hs_fps, hv.frames, hs_last_frame - hs_first_frame, hs_keyframes,
                       hs_sps ? "yes" : "no", hs_pps ? "yes" : "no", hs_bytes_out, vf,
                       hs_gap_frames ? "; frames lost before some frames" : "", hs_fail[0] ? "; then " : "", hs_fail);
            else if (hs_play_ok)
                finish("VIDEO_NONE", "%s; HiSight %dx%d@%d, PLAY accepted, but no video frame (%lld bytes on the video connection)%s%s",
                       mode, hs_w, hs_h, hs_fps, hv.bytes, hs_fail[0] ? "; " : "", hs_fail);
            else
                finish("HISIGHT_FAILED", "%s; HiSight %s (GET %d incl. %d keep-alive, SET %d, triggers %d%s%s)", mode,
                       hs_fail[0] ? hs_fail : "negotiation did not reach PLAY", hs.gets, hs.keepalives, hs.sets, hs.triggers,
                       hs_end_reason ? "; " : "", hs_end_reason ? hs_reason(hs_end_reason) : "");
        } else if (dm.display_port)
            finish("DISPLAY_PORT", "%s, DMSDP encrypted, devices exchanged (phone \"%s\", services mask 0x%08lx), "
                   "the phone offered HiSight on TCP %d; %d time sync(s), keep-alive %d/%d",
                   mode, dm.peer_name, dm.services_mask, dm.display_port, dm.time_syncs, dm.peer_gets, dm.our_gets);
        else if (dm.failed)
            finish("DMSDP_FAILED", "%s; DMSDP: %s", mode, dm.fail);
        else if (dm.encrypted && dm.peer_info)
            finish("DMSDP_OK", "%s, DMSDP encrypted, devices exchanged (phone \"%s\", services %s 0x%08lx), no HiSight port%s",
                   mode, dm.peer_name, dm.services_requested ? "mask" : "not requested", dm.services_mask,
                   dm.keepalive_timeout ? "; keep-alive timed out" : "");
        else if (dm.encrypted)
            finish("DMSDP_OK", "%s, DMSDP encrypted, but no device info from the phone%s", mode,
                   dm.keepalive_timeout ? "; keep-alive timed out" : "");
        else if (!st->dm_conns)
            finish("DMSDP_NO_CONNECT", "%s; business 20 accepted on TCP %u (%d time(s)), the phone never connected there",
                   mode, opt.dmsdp_port, st->dmsdp_offered);
        else if (!st->dmc_conns)
            finish("DMSDP_NO_CONNECT", "%s; business-20 negotiation %s, the phone never connected to the control port %u",
                   mode, dm.negotiations ? "answered" : "not received", opt.dmsdp_cport);
        else
            finish("DMSDP_FAILED", "%s; control connection open, but the phone did not choose encryption", mode);
    } else if (opt.pair && st->auth_status > 0) {
        char next[96] = "nothing else";
        if (st->dmsdp_requests) snprintf(next, sizeof next, "business 20 (DMSDP) %d time(s)", st->dmsdp_requests);
        else if (st->other_requests) snprintf(next, sizeof next, "%d other socket request(s)", st->other_requests);
        finish("AUTH_OK", "%s succeeded (phone HiCar version \"%s\"); afterwards the phone asked for %s",
               st->auth_mode == HA_MODE_PIN ? "first pairing with the PIN" : "trusted reconnect", st->phone_version, next);
    } else if (opt.pair && st->auth_status < 0)
        finish("AUTH_FAILED", "%s", st->auth_fail);
    else if (opt.pair && st->auth_offered && !st->auth_conns)
        finish("AUTH_NO_CONNECT", "business 19 accepted on TCP %u (%d time(s)), the phone never connected there",
               opt.auth_port, st->auth_offered);
    else if (st->plaintext_auth)
        finish("PLAINTEXT_OK", "phone asked encryption=%ld, accepted plaintext and requested pairing (business 19)", st->enc_request);
    else if (st->encrypted_rx)
        finish("PHONE_ENCRYPTED", "phone asked encryption=%ld and sent %d encrypted frames after we declined",
               st->enc_request, st->encrypted_rx);
    else if (st->closed)
        finish("PHONE_CLOSED", "phone asked encryption=%ld and closed the connection (handshake answered: %s)",
               st->enc_request, st->handshake ? "yes" : "no");
    else
        finish("NO_REQUEST", "handshake %s, encryption=%ld, no socket request in time",
               st->handshake ? "answered" : "not seen", st->enc_request);
}

/* ---- main -------------------------------------------------------------------------- */
static void load_conf(const char *path)
{
    char line[512];
    FILE *f = fopen(path, "r");
    if (!f) { lg("config %s: %s (defaults used)", path, strerror(errno)); return; }
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='), *v; size_t n;
        if (line[0] == '#' || !eq) continue;
        *eq = 0; v = eq + 1; n = strlen(v);
        while (n && (v[n - 1] == '\n' || v[n - 1] == '\r' || v[n - 1] == ' ')) v[--n] = 0;
#define S(k, field) else if (!strcmp(line, k)) snprintf(opt.field, sizeof opt.field, "%s", v)
#define I(k, field) else if (!strcmp(line, k)) opt.field = atoi(v)
        if (0) {}
        S("model", model); S("bt", bt); S("ip", ip);
        I("wait_phone", wait_phone); I("wait_ncm", wait_ncm); I("wait_connect", wait_connect);
        I("session", session); I("decline", decline);
        else if (!strcmp(line, "port")) opt.port = (unsigned)atoi(v);
        else if (!strcmp(line, "firewall")) fw_enable = atoi(v);
        S("auth_version", auth_version); S("brand", brand);
        I("pair", pair); I("auth_wait", auth_wait); I("after_auth", after_auth);
        else if (!strcmp(line, "auth_port")) opt.auth_port = (unsigned)atoi(v);
        S("name", name); S("density", density);
        I("dmsdp", dmsdp); I("display", display); I("width", width); I("height", height); I("dpi", dpi); I("fps", fps);
        I("dmsdp_wait", dmsdp_wait); I("after_dmsdp", after_dmsdp); I("unload_wait", unload_wait);
        I("hisight", hisight); I("hisight_seconds", hs_seconds); I("hisight_bitrate", hs_bitrate);
        I("hisight_max_mb", hs_max_mb); I("hisight_wait", hs_wait);
        I("view_seconds", view_seconds); I("audio", audio); I("audio_tcp", audio_tcp); I("view_gui_alpha", view_gui_alpha);
        I("keys", keys); I("keys_grab", keys_grab); I("key_cw", key_cw); I("key_ccw", key_ccw); S("keys_dev", keys_dev);
        I("key_home", key_home); I("key_e", key_e); I("key_r", key_r); I("key_t", key_t);
        I("audio_play", audio_play); S("audio_device", audio_dev); S("audio_stream", audio_stream);
        I("audio_pcm", audio_pcm); I("record_live", record_live); S("audio_codecs", audio_codecs); S("key_map", key_map);
        I("key_answer", key_answer); I("key_hangup", key_hangup); I("key_hangup_voice", key_hangup_voice); I("key_voice", key_voice); I("voice_cmd", voice_cmd); I("modem", modem); I("button_port", button_port); I("hot_keys", hot_keys); I("back_voice", back_voice); I("volume_popup", volume_popup); I("split_audio", split_audio);
        I("mic", mic); I("mic_bitrate", mic_bitrate); I("mic_out_seconds", mic_out_seconds);
        S("mic_cmd", mic_cmd); S("mic_device", mic_dev);
        I("nav_hud", nav_hud);
        I("nav_meta", nav_meta); S("auth_model", auth_model); S("input_features", input_features); S("primary_input", primary_input); S("identity_bt", identity_bt); S("music_gain_db", music_gain_db);
        I("home_hold_ms", home_hold_ms); I("log_max_kb", log_max_kb);
        else if (!strcmp(line, "audio_port")) opt.audio_port = (unsigned)atoi(v);
        else if (!strcmp(line, "dmsdp_port")) opt.dmsdp_port = (unsigned)atoi(v);
        else if (!strcmp(line, "dmsdp_control_port")) opt.dmsdp_cport = (unsigned)atoi(v);
#undef S
#undef I
    }
    fclose(f);
}

static void on_signal(int s) { (void)s; stop_flag = 1; }

static void usage(void)
{
    fprintf(stderr, VERSION "\nusage: hicar-probe [--conf F] [--log F] [--result F] [--say SCRIPT]\n"
            "  [--carinfo-out F] [--sysfs DIR] [--usbfs DIR] [--no-usb] [--no-modules]\n"
            "  [--identity-bt AA:BB:CC:DD:EE:FF (the deviceId's address; default bt)]\n"
            "  [--port N] [--wait-phone S] [--wait-connect S] [--session S] [--echo] [--version]\n"
            "  [--no-firewall] [--iptables PATH]\n"
            "  [--no-pair] [--auth-port N] [--state F] [--auth-wait S] [--after-auth S] [--pin NNNNNN]\n"
            "  [--no-dmsdp] [--dmsdp-port N (control N+1)] [--no-display] [--after-dmsdp S]\n"
            "  [--iface IFACE (with --no-usb: the phone's interface: frame log, keep our address; tests)]\n"
            "  [--unload-wait S] [--test-ncm-wait S (tests: only wait for cdc_ncm to be unbound)]\n"
            "  [--no-hisight] [--hisight-seconds S] [--hisight-wait S] [--video-out F]\n"
            "  [--view PATH --view-log F --view-seconds S] [--no-audio] [--audio-port N] [--audio-out F]\n"
            "  [--no-keys] [--keys-dev F (the knob's event device; tests: a FIFO)]\n"
            "  [--no-play] [--audio-log F] [--audio-stream NAME|- (focus; - = none)] [--audio-pcm] [--record-live]\n"
            "  [--audio-codecs aac,pcm] [--audio-device D1,D2 --audio-stream S1,S2]\n");
}

int main(int argc, char **argv)
{
    nb_identity id; uint8_t ci[NB_CARINFO_LEN];
    usbdev devs[MAX_DEV]; int ndev = 0, i, ls = -1;
    usbdev phone; char ifname[IFNAMSIZ] = "";
    sess_state st;
    struct sigaction sa;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
#define P(name, field) else if (!strcmp(a, name) && v) { snprintf(opt.field, sizeof opt.field, "%s", v); i++; }
        if (!strcmp(a, "--version")) { puts(VERSION); return 0; }
        if (!strcmp(a, "--mic-level") && v) {   /* 13: start.sh's capture check: S16LE mono file -> one line */
            FILE *f = fopen(v, "rb"); int16_t s[4096]; size_t n; mic_meter m;
            memset(&m, 0, sizeof m);
            if (!f) { printf("MIC_LEVEL %s: %s\n", v, strerror(errno)); return 1; }
            while ((n = fread(s, 2, 4096, f)) > 0) mic_meter_add(&m, s, n);
            fclose(f);
            printf("MIC_LEVEL %lld samples (%.2f s at 48 kHz), rms %.1f dB, peak %.1f dB%s\n", m.n, m.n / 48000.0,
                   mic_meter_rms_db10(&m) / 10.0, mic_meter_peak_db10(&m) / 10.0, !m.n ? " (nothing captured)" : !m.peak ? " (digital silence)" : "");
            return 0;
        }
        else if (!strcmp(a, "--keep-addr") && v) {      /* offline test (root, a dummy interface) */
            keep_addr(v);
            return 0;
        }
        else if (!strcmp(a, "--fw-test") && v) {        /* offline test: open + close (with --iptables) */
            fw_open(v); fw_close();
            return 0;
        }
        else if (!strcmp(a, "--describe-hex") && v) {   /* offline test of the frame log */
            uint8_t fr[1500]; size_t k, fn = strlen(v) / 2; char d[200]; uint32_t s;
            if (fn > sizeof fr) fn = sizeof fr;
            for (k = 0; k < fn; k++) { unsigned x; sscanf(v + 2 * k, "%2x", &x); fr[k] = (uint8_t)x; }
            describe_frame(fr, fn, d, sizeof d, &s);
            puts(d);
            return 0;
        }
        else if (!strcmp(a, "--conf") && v) { load_conf(v); i++; }
        P("--log", log) P("--result", result) P("--say", say) P("--carinfo-out", carinfo_out)
        P("--sysfs", sysfs) P("--usbfs", usbfs)
        else if (!strcmp(a, "--iptables") && v) { snprintf(fw_cmd, sizeof fw_cmd, "%s", v); i++; }
        else if (!strcmp(a, "--no-firewall")) fw_enable = 0;
        else if (!strcmp(a, "--no-usb")) opt.no_usb = 1;
        else if (!strcmp(a, "--iface") && v) { snprintf(opt.iface, sizeof opt.iface, "%s", v); i++; }
        else if (!strcmp(a, "--no-modules")) opt.no_modules = 1;
        else if (!strcmp(a, "--fake-carinfo")) opt.fake_carinfo = 1;   /* offline test only */
        else if (!strcmp(a, "--wait-ncm") && v) { opt.wait_ncm = atoi(v); i++; }
        else if (!strcmp(a, "--echo")) opt.decline = 0;
        else if (!strcmp(a, "--port") && v) { opt.port = (unsigned)atoi(v); i++; }
        else if (!strcmp(a, "--wait-phone") && v) { opt.wait_phone = atoi(v); i++; }
        else if (!strcmp(a, "--wait-connect") && v) { opt.wait_connect = atoi(v); i++; }
        else if (!strcmp(a, "--session") && v) { opt.session = atoi(v); i++; }
        else if (!strcmp(a, "--no-pair")) opt.pair = 0;
        else if (!strcmp(a, "--no-dmsdp")) opt.dmsdp = 0;
        else if (!strcmp(a, "--no-display")) opt.display = 0;
        else if (!strcmp(a, "--dmsdp-port") && v) { opt.dmsdp_port = (unsigned)atoi(v); opt.dmsdp_cport = opt.dmsdp_port + 1; i++; }
        else if (!strcmp(a, "--after-dmsdp") && v) { opt.after_dmsdp = atoi(v); i++; }
        else if (!strcmp(a, "--unload-wait") && v) { opt.unload_wait = atoi(v); i++; }
        else if (!strcmp(a, "--test-ncm-wait") && v) { opt.test_ncm_wait = atoi(v); i++; }
        else if (!strcmp(a, "--no-hisight")) opt.hisight = 0;
        else if (!strcmp(a, "--hisight-seconds") && v) { opt.hs_seconds = atoi(v); i++; }
        else if (!strcmp(a, "--hisight-wait") && v) { opt.hs_wait = atoi(v); i++; }
        else if (!strcmp(a, "--video-out") && v) { snprintf(opt.video_out, sizeof opt.video_out, "%s", v); i++; }
        else if (!strcmp(a, "--view") && v) { snprintf(opt.view, sizeof opt.view, "%s", v); i++; }
        else if (!strcmp(a, "--view-log") && v) { snprintf(opt.view_log, sizeof opt.view_log, "%s", v); i++; }
        else if (!strcmp(a, "--view-seconds") && v) { opt.view_seconds = atoi(v); i++; }
        else if (!strcmp(a, "--view-gui-alpha") && v) { opt.view_gui_alpha = atoi(v); i++; }
        else if (!strcmp(a, "--no-keys")) opt.keys = 0;
        else if (!strcmp(a, "--no-play")) opt.audio_play = 0;
        else if (!strcmp(a, "--audio-pcm")) opt.audio_pcm = 1;
        else if (!strcmp(a, "--key-map") && v) { snprintf(opt.key_map, sizeof opt.key_map, "%s", v); i++; }
        else if (!strcmp(a, "--audio-codecs") && v) { snprintf(opt.audio_codecs, sizeof opt.audio_codecs, "%s", v); i++; }
        else if (!strcmp(a, "--audio-device") && v) { snprintf(opt.audio_dev, sizeof opt.audio_dev, "%s", v); i++; }
        else if (!strcmp(a, "--record-live")) opt.record_live = 1;
        else if (!strcmp(a, "--audio-log") && v) { snprintf(opt.audio_log, sizeof opt.audio_log, "%s", v); i++; }
        else if (!strcmp(a, "--audio-stream") && v) { snprintf(opt.audio_stream, sizeof opt.audio_stream, "%s", v); i++; }
        else if (!strcmp(a, "--keys-dev") && v) { snprintf(opt.keys_dev, sizeof opt.keys_dev, "%s", v); i++; }
        else if (!strcmp(a, "--no-audio")) opt.audio = 0;
        else if (!strcmp(a, "--audio-port") && v) { opt.audio_port = (unsigned)atoi(v); i++; }
        else if (!strcmp(a, "--audio-out") && v) { snprintf(opt.audio_out, sizeof opt.audio_out, "%s", v); i++; }
        else if (!strcmp(a, "--mic-out") && v) { snprintf(opt.mic_out, sizeof opt.mic_out, "%s", v); i++; }   /* 13 */
        else if (!strcmp(a, "--mic-log") && v) { snprintf(opt.mic_log, sizeof opt.mic_log, "%s", v); i++; }
        else if (!strcmp(a, "--mic-cmd") && v) { snprintf(opt.mic_cmd, sizeof opt.mic_cmd, "%s", v); i++; }
        else if (!strcmp(a, "--mic-device") && v) { snprintf(opt.mic_dev, sizeof opt.mic_dev, "%s", v); i++; }
        else if (!strcmp(a, "--mic") && v) { opt.mic = atoi(v); i++; }
        else if (!strcmp(a, "--nav-out") && v) { snprintf(opt.nav_out, sizeof opt.nav_out, "%s", v); i++; }   /* 13.2 */
        else if (!strcmp(a, "--nav-meta") && v) { opt.nav_meta = atoi(v); i++; }
        else if (!strcmp(a, "--home-hold-ms") && v) { opt.home_hold_ms = atoi(v); i++; }   /* 14 */
        else if (!strcmp(a, "--voice-cmd") && v) { opt.voice_cmd = atoi(v); i++; }   /* 14.2 */
        else if (!strcmp(a, "--modem") && v) { opt.modem = atoi(v); i++; }   /* 14.5 */
        else if (!strcmp(a, "--button-port") && v) { opt.button_port = atoi(v); i++; }   /* 14.7 */
        else if (!strcmp(a, "--hot-keys") && v) { opt.hot_keys = atoi(v); i++; }   /* 14.8 */
        else if (!strcmp(a, "--back-voice") && v) { opt.back_voice = atoi(v); i++; }   /* 14.8 */
        else if (!strcmp(a, "--volume-popup") && v) { opt.volume_popup = atoi(v); i++; }
        else if (!strcmp(a, "--split-audio") && v) { opt.split_audio = atoi(v); i++; }
        else if (!strcmp(a, "--music-gain-db") && v) { snprintf(opt.music_gain_db, sizeof opt.music_gain_db, "%s", v); i++; }   /* 14.14 */
        else if (!strcmp(a, "--view-seconds-unlimited")) opt.view_seconds = 0;
        else if (!strcmp(a, "--log-max-kb") && v) { opt.log_max_kb = atoi(v); i++; }
        else if (!strcmp(a, "--input-features") && v) { snprintf(opt.input_features, sizeof opt.input_features, "%s", v); i++; }   /* 14.15 */
        else if (!strcmp(a, "--identity-bt") && v) { snprintf(opt.identity_bt, sizeof opt.identity_bt, "%s", v); i++; }   /* 14.16 */
        else if (!strcmp(a, "--primary-input") && v) { snprintf(opt.primary_input, sizeof opt.primary_input, "%s", v); i++; }
        else if (!strcmp(a, "--auth-model") && v) { snprintf(opt.auth_model, sizeof opt.auth_model, "%s", v); i++; }   /* 13.2.1 */
        else if (!strcmp(a, "--dmsdp-wait") && v) { opt.dmsdp_wait = atoi(v); i++; }
        else if (!strcmp(a, "--auth-port") && v) { opt.auth_port = (unsigned)atoi(v); i++; }
        else if (!strcmp(a, "--auth-wait") && v) { opt.auth_wait = atoi(v); i++; }
        else if (!strcmp(a, "--after-auth") && v) { opt.after_auth = atoi(v); i++; }
        P("--state", state)
        P("--pin", pin)   /* offline tests only: a fixed PIN instead of a random one */
        else { usage(); return 2; }
#undef P
    }
    if (opt.log[0] && !(logf_ = fopen(opt.log, "a"))) { perror(opt.log); return 2; }
    memset(&sa, 0, sizeof sa); sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN); signal(SIGCHLD, SIG_IGN);
    memset(&st, 0, sizeof st); st.enc_request = -1;

    if (opt.test_ncm_wait >= 0) {   /* tests: the wait before unloading cdc_ncm, alone */
        int n = ncm_wait_unbound(opt.test_ncm_wait);
        printf("still bound: %d\n", n);
        return 0;
    }
    lg("%s: model %s (handshake %s) bt %s ip %s port %u decline %d wait_phone %d wait_ncm %d firewall %s", VERSION, opt.model, opt.auth_model[0] ? opt.auth_model : opt.model,
       opt.bt, opt.ip, opt.port, opt.decline, opt.wait_phone, opt.wait_ncm, fw_enable ? fw_cmd : "off");
    if (opt.pair)
        lg("pairing on: auth port %u, envelope version \"%s\", brand \"%s\", auth wait %d s, watch %d s after",
           opt.auth_port, opt.auth_version, opt.brand, opt.auth_wait, opt.after_auth);
    if (opt.pair && opt.dmsdp)
        lg("DMSDP on: business 20 on TCP %u, control on TCP %u, name \"%s\", display %s (%dx%d, dpi %d, %d fps, density %s)",
           opt.dmsdp_port, opt.dmsdp_cport, opt.name, opt.display ? "declared" : "not declared",
           opt.width, opt.height, opt.dpi, opt.fps, opt.density);
    else lg("pairing off (pair=0): every socket request is rejected");
    if (opt.pair && opt.dmsdp && opt.audio) {
        struct sockaddr_in a; int one = 1;
        au_ls = listen_on(opt.audio_port);
        au_us = socket(AF_INET, SOCK_DGRAM, 0);
        if (au_us >= 0) {
            setsockopt(au_us, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
            memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons((uint16_t)opt.audio_port); a.sin_addr.s_addr = htonl(INADDR_ANY);
            if (bind(au_us, (struct sockaddr *)&a, sizeof a)) { lg("audio: UDP %u: %s", opt.audio_port, strerror(errno)); close(au_us); au_us = -1; }
            else lg("listening on 0.0.0.0:%u (UDP, audio)", opt.audio_port);
        }
        if (opt.audio_out[0] && !(au_file = fopen(opt.audio_out, "wb"))) lg("audio: %s: %s", opt.audio_out, strerror(errno));
        if (opt.audio_out[0]) {   /* 12.2: each stream also on its own, next to audio.aac */
            char *sl; snprintf(au_sdir, sizeof au_sdir, "%s", opt.audio_out);
            if ((sl = strrchr(au_sdir, '/'))) *sl = 0; else snprintf(au_sdir, sizeof au_sdir, ".");
        }
        ap_setup();
        {
            char d[300]; ap_describe(d, sizeof d);
            lg("audio on: speaker declared; the phone's audio is received on TCP/UDP %u and logged%s%s", opt.audio_port,
               opt.audio_play && opt.view[0] ? ", played during the live view: " : "", opt.audio_play && opt.view[0] ? d : "");
        }
    }
    if (opt.pair && opt.dmsdp && opt.hisight)
        lg("HiSight on: H.264 %dx%d@%d, gop %d, bitrate %d; record %d s to %s (at most %d MB), wait %d s for the first frame",
           opt.width, opt.height, opt.fps, opt.fps, opt.hs_bitrate, opt.hs_seconds, opt.video_out[0] ? opt.video_out : "(nowhere)",
           opt.hs_max_mb, opt.hs_wait);
    if (nb_parse_model(opt.model, &id) || nb_parse_bt(opt.bt, id.bt) ||
        (opt.identity_bt[0] && (nb_parse_bt(opt.identity_bt, id.id_bt) || !(id.id_bt_set = 1))) ||
        nb_carinfo(&id, opt.ip, opt.port, ci)) {
        finish("ERROR", "bad model / bt / ip / port in the configuration");
        goto out;
    }
    /* Listen first, before carInfo names the port. The unit's firewall (jci-fw.sh: INPUT
     * policy DROP) lets new TCP connections in only on port 36000, and an OEM service holds
     * that port (car run 008); the rule for our port is added once the phone's interface is
     * up (fw_open). */
    if (!opt.no_usb && (ls = listen_on(opt.port)) < 0) { finish("ERROR", "cannot listen on port %u", opt.port); goto out; }
    {
        uint8_t did[32]; char h[65];
        nb_device_id(&id, did); nb_hex(did, 32, 1, h);
        lg("deviceId %s", h);
        if (id.id_bt_set) lg("bt %s announced in carInfo; the deviceId is computed from identity_bt %s", opt.bt, opt.identity_bt);
        lg_hex("carInfo", ci, sizeof ci);
        snprintf(self_id, sizeof self_id, "%s", h);   /* the car's HiChain auth id */
    }
    if (opt.pair) {
        if (!opt.auth_port || opt.auth_port == opt.port || opt.auth_port > 65535 || (auth_ls = listen_on(opt.auth_port)) < 0) {
            lg("no auth listener on port %u: pairing switched off for this run", opt.auth_port);
            opt.pair = 0;
        } else trust_load();
    }
    if (opt.pair && opt.dmsdp) {
        unsigned ps[4] = { opt.port, opt.auth_port, opt.dmsdp_port, opt.dmsdp_cport }; int a, b, clash = 0;
        for (a = 0; a < 4; a++) for (b = a + 1; b < 4; b++) if (ps[a] == ps[b] || !ps[a] || ps[a] > 65535) clash = 1;
        if (clash || (dm_ls = listen_on(opt.dmsdp_port)) < 0 || (dmc_ls = listen_on(opt.dmsdp_cport)) < 0) {
            lg("no DMSDP listeners on ports %u/%u: DMSDP switched off for this run", opt.dmsdp_port, opt.dmsdp_cport);
            if (dm_ls >= 0) { close(dm_ls); dm_ls = -1; }
            opt.dmsdp = 0;
        }
    }
    if (opt.carinfo_out[0]) {
        FILE *f = fopen(opt.carinfo_out, "wb");
        if (f) { fwrite(ci, 1, sizeof ci, f); fclose(f); }
    }

    if (opt.no_usb) {
        if ((ls = listen_on(opt.port)) < 0) { finish("ERROR", "cannot listen on port %u", opt.port); goto out; }
        if (opt.iface[0]) { snprintf(phone_if, sizeof phone_if, "%s", opt.iface); sniff_open(opt.iface); }
        control_phase(ls, &id, &st, -1);
        goto out;
    }

    /* One loop for the whole run. The phone may come and go: usbmgr switches an
     * Android phone into accessory mode (18d1:2d0x) and back, and the user may
     * replug it after switching Android Auto off. Every fresh appearance in
     * normal mode gets a carInfo; every appearance as a CDC NCM device gets the
     * address, and the listener takes the phone's connection. Each carInfo and
     * each configured interface extend the wait, up to a hard limit. */
    ndev = scan_usb(devs, MAX_DEV);
    lg("USB devices at start: %d", ndev);
    for (i = 0; i < ndev; i++) log_dev("present", &devs[i]);
    memset(&phone, 0, sizeof phone);
    {
        double deadline = since() + opt.wait_phone;
        double hard = since() + opt.wait_phone + opt.wait_ncm + opt.wait_connect;
        long seen_dev = -1, aoa_dev = -1;
        int found = 0, driver_ok = 0, carinfo_sent = 0, aoa = 0, configured = 0, ups = 0;
        int found_said = 0, debug_said = 0;
        while (!stop_flag) {
            usbdev *ph = NULL;
            for (i = 0; i < ndev; i++) {
                if (is_phone(&devs[i])) ph = &devs[i];
                if (is_aoa(&devs[i]) && devs[i].dev != aoa_dev) {
                    aoa_dev = devs[i].dev;
                    if (aoa++ == 0)
                        say("手机被切到了安卓模式\n请拔出后重新插入", "Phone switched to Android Auto mode\nUnplug and replug it");
                    lg("android accessory switch #%d on %s", aoa, devs[i].name);
                }
            }
            if (!ph && configured) { configured = 0; fw_close(); }
            if (ph && ph->dev != seen_dev) {            /* the phone (re)appeared */
                int ncm;
                seen_dev = ph->dev; phone = *ph; configured = 0; ifname[0] = 0;
                log_dev("phone", ph);
                /* The interface folders appear a little after the device folder: classifying
                 * at once took an NCM phone for a normal one (car run 003, "Protocol error"). */
                usleep(400000);
                ncm = log_interfaces(ph->name);
                if (!driver_ok) {
                    if (ensure_cdc_ncm()) { finish("NO_DRIVER", "cdc_ncm could not be loaded (see log)"); goto out; }
                    driver_ok = 1;
                }
                if (ls < 0 && (ls = listen_on(opt.port)) < 0) { finish("ERROR", "cannot listen on port %u", opt.port); goto out; }
                if (ph->pid == 0x5000) {
                    /* USB debugging on: the phone ignores carInfo. Say so once and wait for a replug. */
                    if (!debug_said) { say("手机开着 USB 调试\n请关闭后重新插入", "USB debugging is on\nTurn it off and replug"); debug_said = 1; }
                    lg("USB debugging is on (pid 5000): no carInfo, waiting for a replug");
                    found = 1;
                    if (deadline < since() + opt.wait_ncm) deadline = since() + opt.wait_ncm;
                    continue;
                }
                if (!found_said) { say("已找到手机\n请在手机上点「连接」", "Phone found\nTap Connect on the phone"); found_said = 1; }
                found = 1;
                if (ncm) {
                    lg("phone is a CDC NCM device; no carInfo needed");
                } else if (send_carinfo(ph, ci) == 0) {
                    carinfo_sent++;
                    if (deadline < since() + opt.wait_ncm) deadline = since() + opt.wait_ncm;
                } else if (!carinfo_sent) {
                    finish("CARINFO_FAILED", "the carInfo control transfer failed (%s)", mode_of(ph));
                    goto out;
                } else {
                    lg("carInfo failed on this appearance; waiting for the next one");
                }
            }
            if (ph && !configured && find_netif(ph->name, ifname, sizeof ifname) == 0) {
                lg("phone network interface: %s", ifname);
                if (set_addr(ifname, opt.ip) == 0) {
                    configured = 1; ups++;   /* no note: the result note follows soon enough */
                    fw_open(ifname);
                    if (deadline < since() + opt.wait_connect) deadline = since() + opt.wait_connect;
                } else if (find_netif(ph->name, ifname, sizeof ifname) == 0) {
                    finish("ERROR", "cannot configure %s", ifname);
                    goto out;
                } else {
                    lg("%s went away before it could be configured", ifname);
                }
            }
            if (configured) {
                /* frames from the phone (logged) and its connection, whichever comes first */
                double until = since() + 0.2;
                int fd = -1;
                keep_addr(ifname);
                snprintf(phone_if, sizeof phone_if, "%s", ifname);   /* kept during the session too */
                if (pkt_fd < 0) sniff_open(ifname);
                while (fd < 0 && since() < until) {
                    struct pollfd p[2] = { { ls, POLLIN, 0 }, { pkt_fd, POLLIN, 0 } };
                    int r = poll(p, pkt_fd >= 0 ? 2 : 1, 50);
                    if (r <= 0) continue;
                    if (pkt_fd >= 0 && (p[1].revents & (POLLERR | POLLHUP | POLLNVAL))) sniff_close();
                    else if (pkt_fd >= 0 && (p[1].revents & POLLIN)) sniff_read(ifname);
                    if (p[0].revents & POLLIN) fd = try_accept(ls, 0);
                }
                if (fd >= 0) {
                    while (pkt_fd >= 0 && pkt_logged < 300) {   /* what came with it */
                        struct pollfd q = { pkt_fd, POLLIN, 0 };
                        if (poll(&q, 1, 0) <= 0) break;
                        sniff_read(ifname);
                    }
                    control_phase(ls, &id, &st, fd); goto out;   /* the frame log keeps running */
                }
            } else {
                sniff_close();
                usleep(150000);
            }
            if (since() >= deadline || since() >= hard) break;
            usb_diff(devs, &ndev);
        }
        /* Accessory switches tear the network down, so they are the cause to report first. */
        if (!found) finish("NO_PHONE", "no Huawei / Honor phone appeared in %d s", opt.wait_phone);
        else if (debug_said && !carinfo_sent) finish("USB_DEBUG", "the phone only showed up with USB debugging on (pid 5000)");
        else if (aoa) finish("AOA", "the unit switched the phone to Android accessory mode %d time(s); "
                             "carInfo sent %d time(s), USB network up %d time(s), no connection", aoa, carinfo_sent, ups);
        else if (ups) finish("NO_CONNECT", "USB network came up %d time(s), the phone never connected to port %u",
                             ups, opt.port);
        else finish("NO_NCM", "carInfo sent %d time(s), but no CDC NCM network interface appeared", carinfo_sent);
    }

out:
    lg_sync();
    if (opt.view[0]) {   /* 10.1: the stage lines, before the DMSDP state is wiped below */
        if (view_tried) snprintf(stage_view, sizeof stage_view, "VIEW_LIVE %s (%lld frames to the viewer, %lld dropped)",
                                 view_result[0] ? view_result : "NO_RESULT", view_frames, view_drops);
        else snprintf(stage_view, sizeof stage_view, "VIEW_LIVE NOT_RUN (no video was recorded first)");
        if (lost_why[0] && strlen(stage_view) + strlen(lost_why) + 16 < sizeof stage_view)   /* 13.1 */
            snprintf(stage_view + strlen(stage_view), sizeof stage_view - strlen(stage_view), "; ended early: %s", lost_why);
        if (opt.audio_play && opt.audio)   /* 12; 12.2: every player and every data session */
            snprintf(stage_play, sizeof stage_play, "PLAY %s: %lld AAC frame(s) and %lld PCM chunk(s) to %d player(s), %lld dropped, "
                     "%lld stream switch(es), %lld output switch(es) by hand; players: %s; sessions: %s",
                     !view_tried ? "NOT_RUN" : !ap_frames ? "NO_AUDIO" : ap_played ? "PLAYED" : "PLAYER_FAILED",
                     ap_aac, ap_pcm, ap_starts, ap_drops, ap_switches, ap_manual, ap_runs[0] ? ap_runs : "-", ac_tries[0] ? ac_tries : "-");
        if (opt.keys)   /* 11 */
            snprintf(stage_keys, sizeof stage_keys, "KEYS %s: %lld knob event(s), %lld key(s) sent to the phone, %lld not mapped, %lld failed%s",
                     !view_tried ? "NOT_RUN" : kb_sent ? "SENT" : kb_events ? "NONE_SENT" : "NO_KNOB", kb_events, kb_sent, kb_unmapped, kb_failed,
                     kb_exit ? "; left by a unit button" : "");
        if (view_hides && strlen(stage_view) + 48 < sizeof stage_view)   /* 14 */
            snprintf(stage_view + strlen(stage_view), sizeof stage_view - strlen(stage_view), "; hidden %lld time(s) by the car icon", view_hides);
    }
    if (opt.audio && opt.pair && opt.dmsdp && dm_on) au_summary(stage_audio, sizeof stage_audio);
    if (opt.mic && opt.audio && opt.pair && opt.dmsdp && dm_on) {   /* 13 */
        mc_end("run ending");
        snprintf(stage_mic, sizeof stage_mic, "MIC %s: declared %s, %d request(s), %d SETUP, %d PLAY, %lld session(s), %lld capture start(s), "
                 "%lld frame(s) sent (%lld bytes), %lld send / %lld encoder error(s), level rms %d dB peak %d dB; sessions: %s",
                 !dm.mic_announced ? "NOT_ASKED" : !dm.mic_triggers ? "NOT_USED" : !dm.mic_plays ? "NO_PLAY" : !mc_sent ? "NOTHING_SENT" :
                 mic_meter_peak_db10(&mc_mall) < -700 ? "SILENT" : "SENT",
                 dm.mic_announced ? "yes" : "no", dm.mic_triggers, dm.mic_setups, dm.mic_plays, mc_sessions, mc_starts, mc_sent, mc_bytes,
                 mc_send_err, mc_enc_err, mic_meter_rms_db10(&mc_mall) / 10, mic_meter_peak_db10(&mc_mall) / 10, mc_runs[0] ? mc_runs : "-");
    }
    if (mc_file) { fflush(mc_file); fsync(fileno(mc_file)); fclose(mc_file); mc_file = NULL; }
    if (opt.pair && opt.dmsdp && dm_on)   /* 14.5 */
        lg("CALLS: modem %s, %d virtualModem query(s) answered, modemMic %s / modemSpeaker %s declared, "
           "%d call sound session(s), %d call microphone session(s), call state %d",
           opt.modem && opt.mic && opt.audio ? "on" : "off", dm.modem_queries, dm.modem_mic_announced ? "yes" : "no",
           dm.modem_speaker_announced ? "yes" : "no", dm.modem_speaker_triggers, dm.modem_mic_triggers, dm.call_state);
    if (opt.button_port > 0)   /* 14.7 */
        lg("BUTTON: port %d %s, %ld state request(s), %ld HiCar button press(es), %ld reverse camera time(s), %ld volume check(s)", opt.button_port,
           bt_failed ? "not open" : "served", bt_states, bt_shows, cam_ons, bt_views);
    if (opt.hot_keys)   /* 14.8 */
        lg("HOTKEYS: %lld HiCar car key(s) sent (module 1 type 509)", kb_hot);
    if (opt.nav_meta && opt.pair && opt.dmsdp && dm_on)   /* 13.2 */
        snprintf(stage_nav, sizeof stage_nav, "NAV %s: model %s, %d request(s) {\"RequestAAData\":%d}, %d answer(s), %d navigation record(s) (%lld bytes kept)",
                 !dm.nav_requests ? "NOT_ASKED" : !dm.nav_answers ? "NO_ANSWER" : dm.nav_granted == 0 ? "REFUSED" : dm.nav_records ? "DATA" :
                 dm.nav_granted > 0 ? "GRANTED_NO_DATA" : "ANSWERED", opt.auth_model[0] ? opt.auth_model : opt.model, dm.nav_requests, opt.nav_meta, dm.nav_answers, dm.nav_records, nav_bytes);
    if (nav_file) { fflush(nav_file); fsync(fileno(nav_file)); fclose(nav_file); nav_file = NULL; }
    sniff_close();
    fw_close();
    if (ls >= 0) close(ls);
    if (auth_fd >= 0) close(auth_fd);
    if (auth_ls >= 0) close(auth_ls);
    if (dm_fd >= 0) close(dm_fd);
    if (dmc_fd >= 0) close(dmc_fd);
    if (dm_ls >= 0) close(dm_ls);
    if (dmc_ls >= 0) close(dmc_ls);
    dm_wipe(&dm);
    if (hs_on) { hs_free(&hs); hs_video_free(&hv); }
    if (au_file) { fflush(au_file); fsync(fileno(au_file)); fclose(au_file); au_file = NULL; }
    for (i = 0; i < 8; i++) if (au_sfile[i]) { fflush(au_sfile[i]); fsync(fileno(au_sfile[i])); fclose(au_sfile[i]); au_sfile[i] = NULL; }
    if (au_fd >= 0) close(au_fd);
    if (au_ls >= 0) close(au_ls);
    if (au_us >= 0) close(au_us);
    ha_free(&auth);
    hc_wipe(&trust, sizeof trust);
    if (!opt.no_usb) unload_cdc_ncm();
    {   /* 10.1: one more line per stage after the result line */
        const char *vl = stage_view, *al = stage_audio, *kl = stage_keys, *pl = stage_play, *ml = stage_mic, *nl = stage_nav;
        lg("RESULT %s %s", result_code, result_text);
        if (vl[0]) lg("%s", vl);
        if (kl[0]) lg("%s", kl);
        if (al[0]) lg("%s", al);
        if (pl[0]) lg("%s", pl);
        if (ml[0]) lg("%s", ml);
        if (nl[0]) lg("%s", nl);
        if (opt.result[0]) {
            FILE *f = fopen(opt.result, "w");
            if (f) {
                fprintf(f, "%s %s\n", result_code, result_text);
                if (vl[0]) fprintf(f, "%s\n", vl);
                if (kl[0]) fprintf(f, "%s\n", kl);
                if (al[0]) fprintf(f, "%s\n", al);
                if (pl[0]) fprintf(f, "%s\n", pl);
                if (ml[0]) fprintf(f, "%s\n", ml);
                if (nl[0]) fprintf(f, "%s\n", nl);
                fclose(f);
            }
        }
    }
    if (logf_) { fflush(logf_); fsync(fileno(logf_)); fclose(logf_); }
    return strcmp(result_code, "ERROR") == 0 ? 1 : 0;
}
