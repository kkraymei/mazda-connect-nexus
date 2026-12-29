/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "music.h"
#include "../common/hud_out.h"
#include "usb.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_INNER (4u * 1024 * 1024)
#define VIEW_QUEUE_BYTES (MAX_INNER + 4)
#define VIEW_QUEUE_UNITS 8
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif
#define CAPTURE_LIMIT (64u * 1024 * 1024)
#define WIDTH 800
#define HEIGHT 480
#define FPS 30
#define BACK_HOLD_SECONDS 1.2

enum {
    VERSION = 0x18001, VERSION_MATCH = 0x10002, HU_INFO = 0x18003, MD_INFO = 0x10004,
    VIDEO_INIT = 0x18007, VIDEO_INIT_DONE = 0x10008, VIDEO_START = 0x18009,
    VIDEO_PAUSE = 0x1800a, VIDEO_DATA = 0x20001, VIDEO_HEARTBEAT = 0x20002,
    MEDIA_INIT = 0x30001, MEDIA_STOP = 0x30002, MEDIA_PAUSE = 0x30003,
    MEDIA_RESUME = 0x30004, MEDIA_DATA = 0x30006, TTS_INIT = 0x40001,
    TTS_DATA = 0x40003, VOICE_INIT = 0x50002, VOICE_DATA = 0x50003,
    HARD_KEY = 0x68008, MIC_DATA = 0x58001, MIC_WAKEUP = 0x10022,
    MIC_END = 0x10023, MIC_RECOGNIZE = 0x10024, MIC_PREPARE = 0x10071,
    MIC_PREPARED = 0x18072, TEL_INCOMING = 0x10014, TEL_OUTGOING = 0x10015,
    TEL_IDLE = 0x10016, TEL_ACTIVE = 0x10017, NEXT_TURN = 0x10030,
    TTS_END = 0x40002, VOICE_STOP = 0x50004, VOICE_INTERRUPT = 0x50006,
    MODULE_STATUS = 0x10026, NAV_REQUEST = 0x10043, NAV_SUBSCRIBE = 0x18043,
    NAV_REPLY = 0x10044, NAV_ACK = 0x18044, NAV_START = 0x18045, NAV_STOP = 0x18046,
    STATISTIC_INFO = 0x18027, HU_AUTHEN_REQUEST = 0x18048, MD_AUTHEN_RESPONSE = 0x10049,
    HU_AUTHEN_RESULT = 0x1804a, MD_AUTHEN_RESULT = 0x1004b,
    MD_FEATURE_REQUEST = 0x10051, HU_FEATURE_RESPONSE = 0x18052
};
/* 0.11: car run 040, Galaxy Note9: CarLife ran 235 s, then the phone said the head unit is not
 * authorised and ended the session. The phone judges the head unit by the channel number in
 * STATISTIC_INFO (CarlifeStatisticsInfo: 1 cuid, 2 versionName, 3 versionCode, 4 channel,
 * 5 connectCount, 6 connectSuccessCount, 7 connectTime, 8 crashLog; channel 2nnnnnnn, not 20000000 or
 * 20000001), sent after the version, before HU_INFO, as real head units do (CarLifePort, 0x5e). The
 * head unit's own check of the phone (HU_AUTHEN_REQUEST "<16 hex>_1.1.0", MD_AUTHEN_RESPONSE) needs the
 * app's RSA key: the answer is not checked here, HU_AUTHEN_RESULT says true. */
#define CHANNEL "20062100"
#define CUID "cphud-mazda-cmu150"
enum stage { WAIT_VERSION, WAIT_ENCODER, STREAMING };

struct probe {
    const char *port, *viewer, *input, *watch_path;
    int seconds, major, fps, idle_timeout, volume_popup, width, height;   /* 0.10: the size the phone encodes */
    FILE *capture;
    size_t recorded;
    enum stage stage;
    int view_fd, input_fd;
    pid_t view_pid;
    unsigned frames, displayed, dropped;
    uint64_t audio_bytes[3];
    struct music audio[3]; /* media, navigation and voice each own their format and focus session */
    const char *mic_device;
    int mic_fd, voice_active, nav_requested, nav_started;
    int hud;   /* 0.8: send the route to the HUD (../common/hud_out.cpp, as Android Auto does) */
    uint32_t call_state;
    pid_t mic_pid;
    unsigned char pcm[1024];
    size_t mic_used;
    unsigned mic_frames;
    int have_video, waiting_idr, capture_full;
    unsigned char *view_pending;
    size_t view_head, view_tail, view_sent;
    unsigned view_queued;
    unsigned char sps[4096], pps[4096];
    size_t sps_size, pps_size;
    double deadline, back_since, last_video;
    int home_down, back_voice;
    int connects, authorised;   /* 0.11: authorised: -1 unknown, 0 no, 1 yes (MD_AUTHEN_RESULT) */
    char auth_random[32];
    unsigned keys_sent;
    /* 0.9 resident (hicard.sh): the home screen's button script (hicar-button.js) on 127.0.0.1:button_port;
     * CarLife hidden (long BACK, reverse camera) while the session, sound and HUD go on */
    int button_port, bt_fd, hidden, hidden_by_camera, cam_on;
    long bt_states, bt_shows, bt_views, cam_ons, hides;
};

static volatile sig_atomic_t stopping;

static void stop(int sig) { (void)sig; stopping = 1; }

static const char *interrupted(const void *context)
{
    const struct probe *p = context;
    if (stopping) return "STOPPED";
    if (p->watch_path && access(p->watch_path, F_OK) < 0) return "MEDIA_REMOVED";
    return NULL;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(unsigned char *p, uint32_t value)
{
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}

static int send_packet(const struct probe *p, uint32_t id, const unsigned char *payload,
                       size_t size)
{
    unsigned char outer[8], inner[12 + sizeof p->pcm] = {0};
    size_t header = id == MIC_DATA ? 12 : 8;
    if (size > sizeof inner - header) return -1;
    put32(outer, id >> 16);
    put32(outer + 4, size + header);
    if (id == MIC_DATA) put32(inner, size);
    else { inner[0] = size >> 8; inner[1] = size; }
    put32(inner + header - 4, id);
    if (size) memcpy(inner + header, payload, size);
    if (p->port) {
        unsigned timeout = id == VERSION ? 3000 : 1000;
        if (carlife_usb_write(outer, sizeof outer, timeout) < 0 ||
            carlife_usb_write(inner, size + header, timeout) < 0) return -1;
    } else if (fwrite(outer, sizeof outer, 1, stdout) != 1 ||
               fwrite(inner, size + header, 1, stdout) != 1 || fflush(stdout)) {
        return -1;
    }
    if (id != MIC_DATA) fprintf(stderr, "TX %05x (%zu bytes)\n", id, size);
    return 0;
}

static void mic_stop(struct probe *p)
{
    if (p->mic_pid <= 0) return;
    close(p->mic_fd);
    p->mic_fd = -1;
    p->mic_used = 0;
    kill(p->mic_pid, SIGTERM);
    for (int i = 0; i < 20; i++) {
        if (waitpid(p->mic_pid, NULL, WNOHANG) == p->mic_pid) break;
        usleep(10000);
        if (i == 19) {
            kill(p->mic_pid, SIGKILL);
            while (waitpid(p->mic_pid, NULL, 0) < 0 && errno == EINTR) {}
        }
    }
    p->mic_pid = 0;
    fprintf(stderr, "MIC closed, session total %u frames\n", p->mic_frames);
}

static void mic_start(struct probe *p)
{
    if (!p->mic_device || p->mic_pid > 0) return;
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) < 0) { perror("MIC pipe"); return; }
    if (fcntl(ends[0], F_SETFL, O_NONBLOCK) < 0) {
        perror("MIC nonblocking");
        close(ends[0]); close(ends[1]);
        return;
    }
    pid_t child = fork();
    if (child == 0) {
        if (dup2(ends[1], STDOUT_FILENO) < 0) _exit(127);
        close(ends[0]); close(ends[1]);
        execlp("arecord", "arecord", "-q", "-D", p->mic_device, "-t", "raw",
               "-f", "S16_LE", "-r", "16000", "-c", "1", (char *)NULL);
        perror("MIC arecord");
        _exit(127);
    }
    close(ends[1]);
    if (child < 0) { perror("MIC fork"); close(ends[0]); return; }
    p->mic_pid = child;
    p->mic_fd = ends[0];
    fprintf(stderr, "MIC requested 16000 Hz mono on %s\n", p->mic_device);
}

static int mic_pump(struct probe *p)
{
    /* USB reads can wait 100 ms. Send several 32 ms frames, then service the phone. */
    for (int i = 0; p->mic_fd >= 0 && i < 8; i++) {
        ssize_t n = read(p->mic_fd, p->pcm + p->mic_used, sizeof p->pcm - p->mic_used);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) break;
        if (n <= 0) {
            fprintf(stderr, "MIC recorder ended\n");
            mic_stop(p);
            break;
        }
        p->mic_used += n;
        if (p->mic_used == sizeof p->pcm) {
            if (send_packet(p, MIC_DATA, p->pcm, sizeof p->pcm) < 0) return -1;
            p->mic_frames++;
            p->mic_used = 0;
        }
    }
    return 0;
}

static int varint(const unsigned char **begin, const unsigned char *end, uint64_t *value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 64 && *begin < end; shift += 7) {
        unsigned byte = *(*begin)++;
        if (shift == 63 && byte > 1) return -1;
        *value |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128)) return 0;
    }
    return -1;
}

struct field {
    unsigned number, wire;
    uint64_t value;
    const unsigned char *bytes;
    size_t length;
};

static int next_field(const unsigned char **pos, const unsigned char *end, struct field *f)
{
    uint64_t key, len;
    if (varint(pos, end, &key) < 0 || key < 8 || key > UINT32_MAX) return -1;
    f->number = key >> 3;
    f->wire = key & 7;
    switch (f->wire) {
    case 0: return varint(pos, end, &f->value);
    case 1: len = 8; break;
    case 2: if (varint(pos, end, &len) < 0) return -1; break;
    case 5: len = 4; break;
    default: return -1;
    }
    if (len > (uint64_t)(end - *pos)) return -1;
    f->bytes = *pos;
    f->length = len;
    *pos += f->length;
    return 0;
}

static int read_fields(const unsigned char *data, size_t size, uint64_t fields[3])
{
    const unsigned char *end = data + size;
    unsigned seen = 0;
    while (data < end) {
        struct field f;
        if (next_field(&data, end, &f) < 0) return -1;
        if (f.wire != 0 || f.number > 3) continue;
        unsigned bit = 1u << (f.number - 1);
        if (seen & bit) return -1;
        seen |= bit;
        fields[f.number - 1] = f.value;
    }
    return seen;
}

/* Both status lists and subscription replies carry a count and repeated module records. */
static int module_list(struct probe *p, uint32_t id, const unsigned char *data, size_t size)
{
    const unsigned char *end = data + size;
    uint64_t count = UINT64_MAX;
    size_t entries = 0;
    uint32_t call = p->call_state;
    int voice = p->voice_active, nav_supported = 0;
    while (data < end) {
        struct field f;
        if (next_field(&data, end, &f) < 0) goto bad;
        if (f.number == 1 && f.wire == 0) count = f.value;
        if (f.number != 2 || f.wire != 2) continue;
        uint64_t pair[3] = {0};
        int seen = read_fields(f.bytes, f.length, pair);
        if (seen < 0 || !(seen & 1)) goto bad;
        entries++;
        if (id == NAV_REPLY) {
            if (pair[0] == 0) nav_supported = (seen & 2) && pair[1] == 1;
            continue;
        }
        if (!(seen & 2)) goto bad;
        if (pair[0] == 4) voice = pair[1] == 1;
        if (pair[0] == 1) {
            if (pair[1] == 0) call = TEL_IDLE;
            else if (pair[1] == 1) call = TEL_INCOMING;
            else if (pair[1] == 2) call = TEL_OUTGOING;
            else if (pair[1] == 3) call = TEL_ACTIVE;
            else call = TEL_IDLE;
        }
    }
    if (count != entries) goto bad;
    if (id == MODULE_STATUS) {
        p->call_state = call;
        p->voice_active = voice;
    }
    return nav_supported;
bad:
    fprintf(stderr, "RX %05x malformed module list\n", id);
    return -1;
}

static void log_next_turn(const struct probe *p, const unsigned char *data, size_t size)
{
    const unsigned char *end = data + size;
    struct field fields[7] = {{0}};
    unsigned seen = 0;
    while (data < end) {
        struct field f = {0};
        if (next_field(&data, end, &f) < 0) goto bad;
        if (f.number > 6) continue;
        if (f.wire != (f.number == 3 || f.number == 6 ? 2u : 0u)) goto bad;
        fields[f.number] = f;
        seen |= 1u << f.number;
    }
    if (seen != 0x7e) goto bad;
    fprintf(stderr, "NAV action=%d turn=%d total=%d remaining=%d icon_bytes=%zu road=\"",
            (int32_t)fields[1].value, (int32_t)fields[2].value, (int32_t)fields[4].value,
            (int32_t)fields[5].value, fields[6].length);
    /* Keep UTF-8 road names for comparison with the phone. Bound each diagnostic line. */
    if (fields[3].length > 256) fputs("[over 256 bytes]", stderr);
    else for (size_t i = 0; i < fields[3].length; i++) {
        unsigned char c = fields[3].bytes[i];
        if (c < 32 || c == 127 || c == '"' || c == '\\') fprintf(stderr, "\\x%02x", c);
        else fputc(c, stderr);
    }
    fputs("\"\n", stderr);
    if (p->hud) {
        /* 0.8: the distance to the turn is field 5 (remainDistance) on Baidu CarLife+; the log
         * line above keeps both distances to check that on the car. */
        char road[257];
        size_t n = fields[3].length < sizeof road - 1 ? fields[3].length : sizeof road - 1;
        memcpy(road, fields[3].bytes, n);
        road[n] = 0;
        hud_out_carlife((int32_t)fields[1].value, (int32_t)fields[2].value, road, (int32_t)fields[5].value);
    }
    return;
bad:
    fprintf(stderr, "NAV malformed next-turn message\n");
}

static int viewer_start(struct probe *p)
{
    char seconds[16], fps[16], width[16], height[16];
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) return -1;
    if (fcntl(pipefd[1], F_SETFL, O_NONBLOCK) < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    (void)fcntl(pipefd[1], F_SETPIPE_SZ, 256 * 1024);
    snprintf(seconds, sizeof seconds, "%d", p->seconds ? p->seconds + 5 : 7 * 86400);   /* 0.9: 0 = no limit */
    snprintf(fps, sizeof fps, "%d", p->fps);
    snprintf(width, sizeof width, "%d", p->width ? p->width : WIDTH);
    snprintf(height, sizeof height, "%d", p->height ? p->height : HEIGHT);
    p->view_pid = fork();
    if (p->view_pid == 0) {
        if (dup2(pipefd[0], STDIN_FILENO) < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
            _exit(127);
        long limit = sysconf(_SC_OPEN_MAX);
        if (limit < 0 || limit > 65536) limit = 65536;
        for (int fd = 3; fd < limit; fd++) close(fd);
        const char *args[] = {p->viewer, "--width", width, "--height", height, "--fps", fps,
                              "--seconds", seconds, "--gui-alpha", p->port ? "0" : "-1",
                              p->port && p->volume_popup ? "--volume-popup" : NULL, NULL};
        execv(p->viewer, (char *const *)args);
        _exit(127);
    }
    close(pipefd[0]);
    if (p->view_pid < 0) {
        close(pipefd[1]);
        return -1;
    }
    p->view_fd = pipefd[1];
    return 0;
}

static void viewer_stop(struct probe *p)
{
    if (p->view_fd >= 0) close(p->view_fd);
    p->view_fd = -1;
    p->view_head = p->view_tail = p->view_sent = p->view_queued = 0;
    p->waiting_idr = 1;
    if (p->view_pid <= 0) return;
    /* 0.11: car run 040: after the first 235 s session every viewer (HiCar's too) failed with "mem
     * allocation failed" until the unit restarted: a VPU instance lost (3 at most). A viewer killed
     * while it closes the decoder loses it, so SIGKILL comes only 15 s after the end of input. */
    int status = 0, reaped = 0, i;
    for (i = 0; i < 150; i++) {
        reaped = waitpid(p->view_pid, &status, WNOHANG) == p->view_pid;
        if (reaped) break;
        if (i == 30) kill(p->view_pid, SIGTERM);
        usleep(100000);
    }
    if (!reaped) {
        fprintf(stderr, "VIEW still running 15 s after its input ended: SIGKILL (its VPU instance may be lost)\n");
        kill(p->view_pid, SIGKILL);
        while (waitpid(p->view_pid, &status, 0) < 0 && errno == EINTR) {}
    }
    p->view_pid = 0;
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    fprintf(stderr, "VIEW exit=%d after %.1f s%s\n", exit_code, i / 10.0,
            WIFSIGNALED(status) ? " (killed by a signal)" : "");
    if (p->port && exit_code != 0) {
        pid_t restore = fork();
        if (restore == 0) {
            execl(p->viewer, p->viewer, "--restore-gui", (char *)NULL);
            _exit(127);
        }
        if (restore > 0) while (waitpid(restore, &status, 0) < 0 && errno == EINTR) {}
    }
}

static int viewer_flush(struct probe *p)
{
    while (p->view_queued) {
        const unsigned char *unit = p->view_pending + p->view_head;
        size_t size = 4 + be32(unit);
        ssize_t written = write(p->view_fd, unit + p->view_sent, size - p->view_sent);
        if (written < 0) {
            if (errno == EAGAIN || errno == EINTR) return 0;
            fprintf(stderr, "VIEW PIPE_WRITE_FAILED: %s\n", strerror(errno));
            return -1;
        }
        p->view_sent += (size_t)written;
        if (p->view_sent != size) return 0;
        p->view_sent = 0;
        p->view_head += size;
        p->view_queued--;
        ++p->displayed;
        if (p->input && p->input_fd < 0) {   /* 0.9: again after CarLife was hidden */
            p->input_fd = open(p->input, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (p->input_fd < 0 || ioctl(p->input_fd, EVIOCGRAB, 1) < 0) {
                fprintf(stderr, "INPUT GRAB_FAILED: %s\n", strerror(errno));
                if (p->input_fd >= 0) close(p->input_fd);
                p->input_fd = -1;
                return -1;
            }
            fprintf(stderr, "HOME projection active, commander grabbed\n");
        }
    }
    p->view_head = p->view_tail = 0;
    return 0;
}

static size_t start_code(const unsigned char *data, size_t size, size_t from)
{
    for (size_t i = from; i + 3 < size; i++) {
        if (!data[i] && !data[i + 1] && (data[i + 2] == 1 ||
            (!data[i + 2] && data[i + 3] == 1 && i + 4 < size))) return i;
    }
    return size;
}

static unsigned nal_flags(struct probe *p, const unsigned char *data, size_t size)
{
    unsigned flags = 0;
    for (size_t i = start_code(data, size, 0); i < size; ) {
        size_t head = i + (data[i + 2] == 1 ? 3 : 4);
        size_t next = start_code(data, size, head + 1);
        size_t len = next - i;
        unsigned type = data[head] & 31;
        flags |= 1u << type;
        if (type == 7 && len <= sizeof p->sps) {
            memcpy(p->sps, data + i, len);
            p->sps_size = len;
        }
        if (type == 8 && len <= sizeof p->pps) {
            memcpy(p->pps, data + i, len);
            p->pps_size = len;
        }
        i = next;
    }
    return flags;
}

static int video(struct probe *p, const unsigned char *data, size_t size)
{
    unsigned flags = nal_flags(p, data, size);
    if (!flags || start_code(data, size, 0) != 0) return -1;
    int idr = (flags & (1u << 5)) != 0;
    const unsigned config_flags = (1u << 7) | (1u << 8);
    int add_config = (flags & config_flags) != config_flags;
    size_t sps = add_config ? p->sps_size : 0;
    size_t pps = add_config ? p->pps_size : 0;
    unsigned char header[4];
    p->frames++;
    if (!p->have_video) {
        if (!idr || !p->sps_size || !p->pps_size) return 0;
        p->have_video = 1;
        p->deadline = p->seconds ? now() + p->seconds : now() + 1e9;   /* 0.9: 0 = until the phone goes */
        fprintf(stderr, "VIDEO_READY: SPS/PPS and IDR (packet %u)\n", p->frames);
    }
    if (p->hidden) return 0;   /* 0.9: hidden: the picture waits (the phone was asked to pause) */
    if (p->cam_on && p->viewer && p->view_fd < 0) {   /* 0.9: reversing as CarLife starts: wait for the camera */
        p->hidden = p->hidden_by_camera = 1;
        p->hides++;
        (void)send_packet(p, VIDEO_PAUSE, NULL, 0);
        fprintf(stderr, "VIEW hidden by the reverse camera (%ld): CarLife's picture waits for it to go\n", p->hides);
        return 0;
    }
    if (p->viewer && p->view_fd < 0 && idr && viewer_start(p) < 0)
        return -1;
    size_t capture_config = p->recorded ? 0 : sps + pps;
    if (p->capture && !p->capture_full &&
        p->recorded + size + capture_config + sizeof header > CAPTURE_LIMIT) {
        p->capture_full = 1;
        fprintf(stderr, "CAPTURE limit reached at %zu bytes\n", p->recorded);
    }
    if (p->capture && !p->capture_full) {
        put32(header, size + capture_config);
        if (fwrite(header, 1, sizeof header, p->capture) != sizeof header ||
            (capture_config && (fwrite(p->sps, 1, sps, p->capture) != sps ||
                                fwrite(p->pps, 1, pps, p->capture) != pps)) ||
            fwrite(data, 1, size, p->capture) != size) {
            fprintf(stderr, "CAPTURE WRITE_FAILED\n");
            return -1;
        }
        p->recorded += size + capture_config + sizeof header;
    }
    if (p->view_fd < 0) return 0;
    if (viewer_flush(p) < 0) return -1;
    if (!p->waiting_idr) sps = pps = 0;
    size_t total = size + sps + pps;
    size_t occupied = p->view_tail - p->view_head;
    if ((p->waiting_idr && !idr) || p->view_queued == VIEW_QUEUE_UNITS ||
        total + 4 > VIEW_QUEUE_BYTES - occupied) {
        p->dropped++;
        p->waiting_idr = 1;
        return 0;
    }
    if (p->view_tail + total + 4 > VIEW_QUEUE_BYTES) {
        memmove(p->view_pending, p->view_pending + p->view_head, occupied);
        p->view_head = 0;
        p->view_tail = occupied;
    }
    unsigned char *unit = p->view_pending + p->view_tail;
    put32(unit, total);
    memcpy(unit + 4, p->sps, sps);
    memcpy(unit + 4 + sps, p->pps, pps);
    memcpy(unit + 4 + sps + pps, data, size);
    p->view_tail += total + 4;
    p->view_queued++;
    p->waiting_idr = 0;
    return viewer_flush(p);
}

static void viewer_drain(struct probe *p)
{
    double deadline = now() + 2;
    while (p->view_queued && now() < deadline) {
        struct pollfd output = {p->view_fd, POLLOUT, 0};
        if (poll(&output, 1, 100) > 0 && viewer_flush(p) < 0) break;
    }
}

/* ---- 0.9: hidden and shown again (resident CarLife) -----------------------------------------
 * Hidden by a long BACK or the reverse camera: the GUI comes back at once, the viewer goes (the
 * camera needs the overlay it holds, as in HiCar 14.12), the keys go back to the unit, and the phone
 * is asked to pause its encoder (VIDEO_PAUSE, what the CarLife head-unit library does when the car
 * shows its own screen). Sound, microphone and the HUD go on. Shown again by the home screen's button
 * or the end of the reverse camera: VIDEO_START, the viewer comes with the next key frame. */
static void view_hide(struct probe *p, const char *why)
{
    if (p->hidden || !p->have_video) return;
    p->hidden = 1;
    p->hides++;
    p->hidden_by_camera = !strcmp(why, "the reverse camera");
    if (p->input_fd >= 0) { close(p->input_fd); p->input_fd = -1; }
    p->home_down = 0;
    p->back_since = 0;
    if (p->view_pid > 0) {
        struct { int enable; int alpha; } ga = {0, 255};
        int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fd >= 0) { (void)ioctl(fd, _IOW('F', 0x21, ga), &ga); close(fd); }
        kill(p->view_pid, SIGTERM);   /* the viewer gives its VPU instance back on SIGTERM (viewer 7) */
    }
    viewer_stop(p);
    (void)send_packet(p, VIDEO_PAUSE, NULL, 0);
    fprintf(stderr, "VIEW hidden by %s (%ld): the unit's screen and keys are back, sound and HUD go on\n",
            why, p->hides);
}

static void view_show(struct probe *p, const char *why)
{
    if (!p->hidden) return;
    if (p->cam_on) { fprintf(stderr, "VIEW not shown by %s: the reverse camera is on\n", why); return; }
    p->hidden = p->hidden_by_camera = 0;
    p->waiting_idr = 1;
    p->last_video = now();
    if (send_packet(p, VIDEO_START, NULL, 0) < 0) fprintf(stderr, "VIEW VIDEO_START not sent\n");
    fprintf(stderr, "VIEW shown again by %s (from the next key frame)\n", why);
}

/* The home screen's button script (hicar-button.js, the same one as HiCar's) loads images from
 * 127.0.0.1:button_port: /state.gif 200 while a CarLife picture exists (shown or hidden), /show.gif
 * shows it again, /view.gif 200 while it is on screen (the volume bar goes over it), /camera-on.gif
 * and /camera-off.gif for the reverse camera, /carlife.gif 200 (the button says CarLife). */
static void button_open(struct probe *p)
{
    struct sockaddr_in a;
    int one = 1;
    p->bt_fd = -1;
    if (p->button_port <= 0) return;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)p->button_port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 4) != 0) {
        fprintf(stderr, "BUTTON cannot listen on 127.0.0.1:%d (%s): no home screen button\n",
                p->button_port, strerror(errno));
        close(fd);
        return;
    }
    p->bt_fd = fd;
    fprintf(stderr, "BUTTON listening on 127.0.0.1:%d\n", p->button_port);
}

static void button_serve(struct probe *p)
{
    static const char ok_h[] = "HTTP/1.0 200 OK\r\nContent-Type: image/gif\r\nContent-Length: 43\r\n"
                               "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
    static const char no_h[] = "HTTP/1.0 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n"
                               "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
    static const unsigned char gif[43] = {
        0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 1, 0, 1, 0, 0x80, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff,
        0x21, 0xf9, 4, 1, 0, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0, 0x3b};
    if (p->bt_fd < 0) return;
    for (int k = 0; k < 4; k++) {
        char req[512];
        ssize_t n = -1;
        int ok = 0, fd = accept(p->bt_fd, NULL, NULL);
        if (fd < 0) return;
        struct pollfd q = {fd, POLLIN, 0};
        if (poll(&q, 1, 300) > 0) n = recv(fd, req, sizeof req - 1, 0);
        if (n <= 0) { close(fd); continue; }
        req[n] = 0;
        if (!strncmp(req, "GET /state.gif", 14)) {
            p->bt_states++;
            ok = p->have_video;
        } else if (!strncmp(req, "GET /show.gif", 13)) {
            p->bt_shows++;
            fprintf(stderr, "BUTTON the home screen's CarLife button (%ld): %s\n", p->bt_shows,
                    p->hidden ? "showing CarLife" : p->have_video ? "CarLife is on screen already" : "no picture yet");
            view_show(p, "the CarLife button");
            ok = p->have_video;
        } else if (!strncmp(req, "GET /view.gif", 13)) {
            p->bt_views++;
            ok = p->view_fd >= 0 && !p->hidden;
        } else if (!strncmp(req, "GET /camera-on.gif", 18)) {
            ok = 1;
            if (!p->cam_on) {
                p->cam_on = 1;
                p->cam_ons++;
                fprintf(stderr, "CAMERA the reverse camera is on (%ld)\n", p->cam_ons);
                view_hide(p, "the reverse camera");
            }
        } else if (!strncmp(req, "GET /camera-off.gif", 19)) {
            ok = 1;
            if (p->cam_on) {
                p->cam_on = 0;
                fprintf(stderr, "CAMERA the reverse camera is off\n");
                if (p->hidden && p->hidden_by_camera) view_show(p, "the end of the reverse camera");
            }
        } else if (!strncmp(req, "GET /carlife.gif", 16)) {
            ok = 1;
        }
        if (send(fd, ok ? ok_h : no_h, ok ? sizeof ok_h - 1 : sizeof no_h - 1, MSG_NOSIGNAL) > 0 && ok)
            (void)send(fd, gif, sizeof gif, MSG_NOSIGNAL);
        close(fd);
    }
}

static int input_events(struct probe *p)
{
    if (p->input_fd < 0) return 0;
    static const unsigned char keys[KEY_MAX + 1] = {
        /* 0.11: car run 040: the knob did nothing in CarLife (turns were MOVE_DOWN / MOVE_UP, which
         * CarLife's own screens ignore): turns are SELECTOR_NEXT 6 / SELECTOR_PREVIOUS 7 now, as the
         * guide's table 10.6-1 has them; HOME is MAIN 0x1e (1 is the phone's HOME: CarLife went away) */
        [KEY_HOME] = 0x1e, [KEY_E] = 9, [KEY_R] = 11, [KEY_BACKSPACE] = 14,
        [KEY_ENTER] = 20, [KEY_LEFT] = 21, [KEY_RIGHT] = 22, [KEY_UP] = 23,
        [KEY_DOWN] = 24, [KEY_M] = 6, [KEY_N] = 7
    };
    struct input_event event;
    for (int i = 0; i < 16; i++) {
        ssize_t n = read(p->input_fd, &event, sizeof event);
        if (n != sizeof event) {
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
            return -1;
        }
        if (event.type != EV_KEY || event.code > KEY_MAX) continue;
        /* One launcher action per physical HOME press, including a hold. */
        if (event.code == KEY_HOME) {
            if (event.value == 1) p->home_down = 1;
            if (event.value != 0 || !p->home_down) continue;
            p->home_down = 0;
        }
        if (event.code == KEY_BACKSPACE) {
            if (event.value == 1 && !p->back_since) {
                p->back_since = now();
                p->back_voice = p->voice_active;
            }
            if (event.value != 0 || !p->back_since) continue;
            if (now() - p->back_since >= BACK_HOLD_SECONDS) return 1;
            p->back_since = 0;
        } else if (event.code != KEY_HOME && event.value != 1) continue;
        unsigned char payload[] = {8, keys[event.code]};
        if (event.code == KEY_BACKSPACE && p->back_voice) {
            if (!p->voice_active) continue;
            payload[1] = 34;
        }
        /* CMU filtered-keyboard0 uses G/Z/X for the three steering-wheel buttons. */
        if (event.code == KEY_G) payload[1] = p->voice_active ? 34 : 33;
        if (event.code == KEY_Z && p->call_state == TEL_INCOMING) payload[1] = 2;
        if (event.code == KEY_X && (p->call_state == TEL_ACTIVE ||
            p->call_state == TEL_INCOMING || p->call_state == TEL_OUTGOING)) payload[1] = 3;
        if (payload[1]) fprintf(stderr, "KEY %u -> %u\n", event.code, payload[1]);
        if (payload[1] && send_packet(p, HARD_KEY, payload, sizeof payload) < 0) return -1;
        if (payload[1]) p->keys_sent++;
    }
    return 0;
}

static size_t put_string(unsigned char *out, unsigned field, const char *text)
{
    size_t n = strlen(text);
    out[0] = (unsigned char)(field << 3 | 2); out[1] = (unsigned char)n;
    memcpy(out + 2, text, n);
    return n + 2;
}

static size_t put_varint(unsigned char *out, unsigned field, unsigned value)
{
    size_t n = 0;
    out[n++] = (unsigned char)(field << 3);
    do { out[n++] = (unsigned char)((value & 0x7f) | (value > 0x7f ? 0x80 : 0)); value >>= 7; } while (value);
    return n;
}

/* 0.11: CarlifeStatisticsInfo (see STATISTIC_INFO); out has room for 96 bytes */
static size_t statistic_info(struct probe *p, unsigned char *out)
{
    size_t n = put_string(out, 1, CUID);
    n += put_string(out + n, 2, "1.0.0");
    n += put_varint(out + n, 3, 1);
    n += put_string(out + n, 4, CHANNEL);
    n += put_varint(out + n, 5, (unsigned)++p->connects);
    n += put_varint(out + n, 6, 1);
    n += put_varint(out + n, 7, 0);
    n += put_string(out + n, 8, "");
    return n;
}

/* Returns a public result identifier for terminal protocol or media errors. */
static const char *receive(struct probe *p, uint32_t id, const unsigned char *body, size_t size)
{
    uint64_t fields[3] = {0};
    unsigned channel = id >> 16;
    struct music *audio = channel >= 3 && channel <= 5 ? &p->audio[channel - 3] : NULL;
    if (id == MEDIA_DATA || id == TTS_DATA || id == VOICE_DATA) {
        p->audio_bytes[(id >> 16) - 3] += size;
        if (p->stage == STREAMING) music_data(audio, body, size, now());
        return NULL;
    }
    if (id != VIDEO_DATA && id != VIDEO_HEARTBEAT)
        fprintf(stderr, "RX %05x (%zu bytes)\n", id, size);
    switch (id) {
    case NAV_REQUEST: {
        static const unsigned char turn_by_turn[] = {8, 1, 18, 2, 8, 0};
        if (p->stage == WAIT_VERSION) return NULL;
        p->nav_requested = 1;
        return send_packet(p, NAV_SUBSCRIBE, turn_by_turn, sizeof turn_by_turn) < 0 ? "TX_FAILED" : NULL;
    }
    case NAV_REPLY: {
        if (!p->nav_requested) return NULL;
        int supported = module_list(p, id, body, size);
        if (supported < 0) return NULL;
        if (send_packet(p, NAV_ACK, NULL, 0) < 0) return "TX_FAILED";
        if (supported && !p->nav_started) {
            static const unsigned char start[] = {8, 1, 18, 4, 8, 0, 16, 1};
            if (send_packet(p, NAV_START, start, sizeof start) < 0) return "TX_FAILED";
        }
        p->nav_started = supported;
        fprintf(stderr, "NAV subscription %s\n", supported ? "started" : "unsupported");
        return NULL;
    }
    case NEXT_TURN:
        log_next_turn(p, body, size);
        return NULL;
    case TEL_INCOMING: case TEL_OUTGOING: case TEL_IDLE: case TEL_ACTIVE:
        p->call_state = id;
        return NULL;
    case MODULE_STATUS:
        module_list(p, id, body, size);
        return NULL;
    case MIC_PREPARE:
        if (p->mic_device && p->stage == STREAMING &&
            send_packet(p, MIC_PREPARED, NULL, 0) < 0) return "TX_FAILED";
        return NULL;
    case MIC_WAKEUP: case MIC_RECOGNIZE:
        if (p->stage == STREAMING) {
            mic_start(p);
        }
        return NULL;
    case MIC_END:
        mic_stop(p);
        return NULL;
    case MD_AUTHEN_RESPONSE: {   /* 0.11: the phone's answer to our challenge: not checked (no key here) */
        static const unsigned char yes[] = {8, 1};
        fprintf(stderr, "AUTH the phone answered the challenge (%zu bytes, not checked): result true\n", size);
        return send_packet(p, HU_AUTHEN_RESULT, yes, sizeof yes) < 0 ? "TX_FAILED" : NULL;
    }
    case MD_FEATURE_REQUEST: {
        /* 0.12: car run 046-047: the knob moved only within CarLife's left bar (turns 6/7, tilt right
         * 22 and OK 20 were all sent): the phone asks for the head unit's features after the
         * authentication and the answer was missing, so CarLife kept its focus system off. Answer
         * CarlifeFeatureConfigList {cnt 1, featureConfig {key "FOCUS_UI", value 1}} (Baidu's
         * CarLife-Vehicle-Lib protos; FOCUS_UI=1 turned the knob focus on in xmz28/CarWithin#241). */
        static const unsigned char features[] = {
            8, 1, 18, 12, 10, 8, 'F', 'O', 'C', 'U', 'S', '_', 'U', 'I', 16, 1
        };
        fprintf(stderr, "FEATURE answered: FOCUS_UI=1 (the knob moves CarLife's focus)\n");
        return send_packet(p, HU_FEATURE_RESPONSE, features, sizeof features) < 0 ? "TX_FAILED" : NULL;
    }
    case MD_AUTHEN_RESULT:
        p->authorised = read_fields(body, size, fields) >= 1 && fields[0] ? 1 : 0;
        fprintf(stderr, "AUTH the phone says this head unit is %s\n", p->authorised ? "authorised" : "NOT authorised");
        return NULL;
    case 0x1006a: case 0x1006c:
    case 0x1006e: case 0x10081: case 0x16001: case 0x16002:
        return "AUTH_REQUIRED";
    case VERSION_MATCH: {
        if (p->stage != WAIT_VERSION) return NULL;
        int seen = read_fields(body, size, fields);
        if (seen < 0 || !(seen & 1)) return "BAD_VERSION_RESPONSE";
        if (fields[0] != 1) return "VERSION_REJECTED";
        static const unsigned char identity[] =
            "\x0a\x05" "Linux" "\x22\x09" "Mazda CMU"
            "\x72\x05" "CPHUD";
        static const unsigned char encoder[] = {
            8, WIDTH % 128 + 128, WIDTH / 128,
            16, HEIGHT % 128 + 128, HEIGHT / 128, 24, FPS
        };
        unsigned char stats[96], challenge[40];
        size_t n = statistic_info(p, stats), c = 0;
        challenge[c++] = 0x0a; challenge[c++] = (unsigned char)strlen(p->auth_random);
        memcpy(challenge + c, p->auth_random, strlen(p->auth_random)); c += strlen(p->auth_random);
        if (send_packet(p, STATISTIC_INFO, stats, n) < 0 ||
            send_packet(p, HU_INFO, identity, sizeof identity - 1) < 0 ||
            send_packet(p, VIDEO_INIT, encoder, sizeof encoder) < 0 ||
            send_packet(p, HU_AUTHEN_REQUEST, challenge, c) < 0) return "TX_FAILED";
        fprintf(stderr, "AUTH channel %s sent, challenge %s\n", CHANNEL, p->auth_random);
        p->stage = WAIT_ENCODER;
        p->deadline = now() + 10;
        return NULL;
    }
    case MD_INFO:
        /* Device identity is unnecessary for this profile and stays out of the logs. */
        return NULL;
    case MEDIA_INIT: case TTS_INIT: case VOICE_INIT:
        if (read_fields(body, size, fields) == 7) {
            fprintf(stderr, "AUDIO channel=%u rate=%llu channels=%llu bits=%llu\n",
                    id >> 16, (unsigned long long)fields[0],
                    (unsigned long long)fields[1], (unsigned long long)fields[2]);
            music_format(audio, fields, now());
        } else {
            fprintf(stderr, "AUDIO channel=%u format unavailable\n", id >> 16);
            music_pause(audio, 1, now());
        }
        return NULL;
    case TTS_END: case VOICE_STOP: case VOICE_INTERRUPT: case MEDIA_STOP: case MEDIA_PAUSE:
        if (id == VOICE_INTERRUPT) {
            if (audio->pending_read >= 0) { close(audio->pending_read); audio->pending_read = -1; }
            if (audio->pid > 0) kill(audio->pid, SIGTERM);
        }
        music_pause(audio, id != MEDIA_PAUSE, now());
        return NULL;
    case MEDIA_RESUME:
        music_resume(audio);
        return NULL;
    case VIDEO_INIT_DONE: {
        if (p->stage != WAIT_ENCODER) return "UNEXPECTED_ENCODER_RESPONSE";
        int seen = read_fields(body, size, fields);
        if (seen != 7 || !fields[0] || !fields[1] || fields[2] > 60)
            return "BAD_ENCODER_RESPONSE";
        fprintf(stderr, "ENCODER mode=%llux%llu@%llu\n", (unsigned long long)fields[0],
                (unsigned long long)fields[1], (unsigned long long)fields[2]);
        /* 0.10: car run 038, a Galaxy Note9 (CarLife+): asked for 800x480, it answered 848x480 and
         * this ended the session. The phone's own size is kept: the viewer is told it, the display
         * scales the picture to the screen. Only sizes no screen here could show still end it. */
        if (fields[0] < 320 || fields[0] > 1920 || fields[1] < 240 || fields[1] > 1088)
            return "MODE_MISMATCH";
        if (fields[0] != WIDTH || fields[1] != HEIGHT)
            fprintf(stderr, "ENCODER asked %dx%d, the phone sends %llux%llu: scaled to the screen\n", WIDTH,
                    HEIGHT, (unsigned long long)fields[0], (unsigned long long)fields[1]);
        p->width = (int)fields[0];
        p->height = (int)fields[1];
        p->fps = fields[2] ? (int)fields[2] : FPS;
        if (send_packet(p, VIDEO_START, NULL, 0) < 0) return "TX_FAILED";
        p->stage = STREAMING;
        p->deadline = now() + 10;
        return NULL;
    }
    case VIDEO_DATA:
        if (!size) { /* Some mobile devices use an empty DATA as a heartbeat. */
            if (p->stage == STREAMING) p->last_video = now();
            return NULL;
        }
        if (p->stage != STREAMING) return "VIDEO_BEFORE_START";
        p->last_video = now();
        return video(p, body, size) < 0 ? "VIDEO_ERROR" : NULL;
    case VIDEO_HEARTBEAT:
        if (p->stage == STREAMING) p->last_video = now();
        return NULL;
    default:
        return NULL;
    }
}

static int read_chunk(const struct probe *p, unsigned char *buffer, size_t size)
{
    /* A split pipe write must not wait a full USB poll before it can make progress. */
    int timeout = p->view_queued ? 5 : 100;
    if (p->port) return carlife_usb_read(buffer, size, timeout);
    struct pollfd input = {STDIN_FILENO, POLLIN, 0};
    int ready = poll(&input, 1, timeout);
    if (ready <= 0) return ready < 0 && errno != EINTR ? -1 : 0;
    ssize_t bytes = read(STDIN_FILENO, buffer, size);
    return bytes > 0 ? (int)bytes : bytes < 0 && errno == EINTR ? 0 : -1;
}

static const char *run(struct probe *p, unsigned char *data)
{
    unsigned char version[] = {8, p->major, 16, 0};
    size_t pending = 0;
    int user_exit = 0;
    if (send_packet(p, VERSION, version, sizeof version) < 0) return "TX_FAILED";
    double tick = now(), last_packet = tick, next_path_check = tick;
    p->deadline = tick + 10;
    while (!stopping && (tick = now()) < p->deadline) {
        if (tick >= next_path_check) {
            const char *reason = interrupted(p);
            if (reason) return reason;
            next_path_check = tick + 0.25;
        }
        button_serve(p);
        if (p->hidden) {   /* 0.9: paused on purpose: the phone may be quiet; a pulled cable still ends the link */
            last_packet = tick;
            p->last_video = tick;
        }
        if (p->have_video && p->idle_timeout) {
            if (tick - last_packet >= p->idle_timeout) return "LINK_IDLE";
            if (tick - p->last_video >= p->idle_timeout) return "VIDEO_IDLE";
        }
        for (int i = 0; i < 3; i++) music_tick(&p->audio[i], tick);
        if (p->view_fd >= 0) {
            struct pollfd viewer = {p->view_fd, 0, 0};
            if (poll(&viewer, 1, 0) > 0) return "VIEW_ENDED";
        }
        int key = input_events(p);
        if (key < 0) return "INPUT_ERROR";
        if (key > 0 || (p->back_since && now() - p->back_since >= BACK_HOLD_SECONDS)) {
            if (p->bt_fd >= 0) {   /* 0.9 resident: a long BACK goes back to the unit; the button returns */
                view_hide(p, "a long BACK");
                p->back_since = 0;
                continue;
            }
            user_exit = 1;
            break;
        }
        if (mic_pump(p) < 0) return "TX_FAILED";
        if (viewer_flush(p) < 0) return "VIEW_ERROR";
        int got = read_chunk(p, data + pending, 16384);
        if (got < 0) {
            fprintf(stderr, "LINK ended at stage %s (%zu unfinished bytes)\n",
                    p->stage == WAIT_VERSION ? "version" : p->stage == WAIT_ENCODER ? "encoder" : "streaming",
                    pending);
            return pending ? "TRUNCATED_PACKET" : p->have_video ? "VIDEO_OK" : "LINK_ENDED";
        }
        pending += got;
        size_t consumed = 0;
        while (pending - consumed >= 8) {
            const unsigned char *outer = data + consumed, *inner = outer + 8;
            uint32_t channel = be32(outer), size = be32(outer + 4);
            size_t header = (channel == 1 || channel == 6) ? 8 : 12;
            if (!channel || channel > 7 || size < header || size > MAX_INNER)
                return "BAD_OUTER_HEADER";
            if (pending - consumed < 8 + size) break;
            uint32_t id = be32(inner + header - 4);
            uint32_t length = header == 8 ? be32(inner) >> 16 : be32(inner);
            if (id >> 16 != channel || length != size - header ||
                (header == 8 && (inner[2] || inner[3]))) return "BAD_INNER_HEADER";
            const char *result = receive(p, id, inner + header, length);
            if (result) return result;
            last_packet = now();
            consumed += 8 + size;
        }
        if (consumed) {
            pending -= consumed;
            memmove(data, data + consumed, pending);
        }
    }
    if (stopping) return "STOPPED";
    if (p->have_video) {
        if (p->nav_started) {
            static const unsigned char unsubscribe[] = {8, 1, 18, 4, 8, 0, 16, 0};
            (void)send_packet(p, NAV_STOP, unsubscribe, sizeof unsubscribe);
        }
        if (p->hud) hud_out_clear();
        (void)send_packet(p, VIDEO_PAUSE, NULL, 0);
        return user_exit ? "USER_EXIT" : "VIDEO_OK";
    }
    return p->stage == WAIT_VERSION ? "VERSION_TIMEOUT" :
           p->stage == WAIT_ENCODER ? "ENCODER_TIMEOUT" : "NO_DECODABLE_VIDEO";
}

int main(int argc, char **argv)
{
    struct probe p = {.seconds = 20, .major = 1, .view_fd = -1, .input_fd = -1, .mic_fd = -1, .bt_fd = -1,
                      .waiting_idr = 1, .audio = {
                          {.fd = -1, .pending_read = -1, .idle_seconds = 2, .label = "MUSIC", .device = "entertainmentMl", .stream = "MLENT"},
                          {.fd = -1, .pending_read = -1, .idle_seconds = 1, .label = "TTS", .device = "informationNavi", .stream = "Navi"},
                          {.fd = -1, .pending_read = -1, .idle_seconds = 1, .label = "VOICE", .device = "vrGeneric", .stream = "SYSVR"}}};
    const char *capture = NULL, *hud_bus = NULL;
    int stdio = 0;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--stdio")) { stdio = 1; continue; }
        if (!strcmp(arg, "--version")) { puts("carlife-probe 0.12"); return 0; }
        if (!strcmp(arg, "--volume-popup")) { p.volume_popup = 1; continue; }
        if (!strcmp(arg, "--hud")) { p.hud = 1; continue; }
        if (++i >= argc) goto usage;
        if (!strcmp(arg, "--usb")) p.port = argv[i];
        else if (!strcmp(arg, "--viewer")) p.viewer = argv[i];
        else if (!strcmp(arg, "--music-player")) p.audio[0].player = argv[i];
        else if (!strcmp(arg, "--prompt-player")) p.audio[1].player = p.audio[2].player = argv[i];
        else if (!strcmp(arg, "--input")) p.input = argv[i];
        else if (!strcmp(arg, "--mic-device")) p.mic_device = argv[i];
        else if (!strcmp(arg, "--capture")) capture = argv[i];
        else if (!strcmp(arg, "--watch-path")) p.watch_path = argv[i];
        else if (!strcmp(arg, "--hud-bus")) { p.hud = 1; hud_bus = argv[i]; }
        else if (!strcmp(arg, "--button-port")) {
            char *end;
            long value = strtol(argv[i], &end, 10);
            if (!*argv[i] || *end || value < 1 || value > 65535) goto usage;
            p.button_port = (int)value;
        } else if (!strcmp(arg, "--major") || !strcmp(arg, "--seconds") || !strcmp(arg, "--idle-timeout")) {
            char *end;
            long value = strtol(argv[i], &end, 10);
            if (!*argv[i] || *end || value < (strcmp(arg, "--seconds") ? 1 : 0) || value > 300) goto usage;   /* 0.9: --seconds 0 = no limit */
            if (!strcmp(arg, "--major")) {
                if (value > 2) goto usage;
                p.major = value;
            } else if (!strcmp(arg, "--seconds")) p.seconds = value;
            else p.idle_timeout = value;
        } else goto usage;
    }
    if (stdio == !!p.port || (p.input && (!p.port || !p.viewer))) goto usage;
    if (capture) {
        int fd = open(capture, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 || !(p.capture = fdopen(fd, "wb"))) {
            perror(capture);
            if (fd >= 0) close(fd);
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    if (p.hud && hud_out_open(hud_bus, NULL) != 0) p.hud = 0;   /* no service bus: no HUD, the rest runs */
    button_open(&p);   /* 0.9: before the phone, so the home screen hears the camera from the start */
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    unsigned char *data = malloc(MAX_INNER + 8 + 16384);
    {   /* 0.11: the challenge, "<16 hex>_1.1.0" (CARLIFE_TEST_RANDOM: fixed, for the tests) */
        unsigned char r[8] = {0};
        const char *fixed = getenv("CARLIFE_TEST_RANDOM");
        int fd = fixed ? -1 : open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { if (read(fd, r, sizeof r) != (ssize_t)sizeof r) memset(r, 0, sizeof r); close(fd); }
        if (fixed) snprintf(p.auth_random, sizeof p.auth_random, "%.16s_1.1.0", fixed);
        else snprintf(p.auth_random, sizeof p.auth_random, "%02x%02x%02x%02x%02x%02x%02x%02x_1.1.0",
                      r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
        p.authorised = -1;
    }
    if (p.viewer) p.view_pending = malloc(VIEW_QUEUE_BYTES);
    const char *result = !data || (p.viewer && !p.view_pending) ? "OUT_OF_MEMORY" : interrupted(&p);
    if (!result && p.port) result = carlife_usb_open(p.port, interrupted, &p);
    if (!result) result = run(&p, data);
    if (p.input_fd >= 0) close(p.input_fd);
    if (p.input) fprintf(stderr, "KEYS sent=%u\n", p.keys_sent);
    fprintf(stderr, "AUTH %s\n", p.authorised < 0 ? "the phone gave no verdict on this head unit" :
            p.authorised ? "authorised by the phone" : "NOT authorised by the phone");
    mic_stop(&p);
    if (p.bt_fd >= 0) {
        close(p.bt_fd);
        fprintf(stderr, "BUTTON port %d: %ld state request(s), %ld button press(es), %ld reverse camera time(s), %ld volume check(s), %ld hide(s)\n",
                p.button_port, p.bt_states, p.bt_shows, p.cam_ons, p.bt_views, p.hides);
    }
    if (p.port) carlife_usb_close();
    for (int i = 0; i < 3; i++) music_pause(&p.audio[i], 1, now());
    if (!strcmp(result, "VIDEO_OK")) viewer_drain(&p);
    viewer_stop(&p);
    for (int i = 0; i < 3; i++) music_finish(&p.audio[i], now());
    if (p.capture && fclose(p.capture)) result = "CAPTURE_WRITE_FAILED";
    free(data);
    free(p.view_pending);
    fprintf(stderr, "AUDIO totals: media=%llu B, navigation=%llu B, voice=%llu B\n",
            (unsigned long long)p.audio_bytes[0], (unsigned long long)p.audio_bytes[1],
            (unsigned long long)p.audio_bytes[2]);
    for (int i = 0; i < 3; i++) {
        const struct music *a = &p.audio[i];
        if (a->player) fprintf(stderr, "%s PCM submitted=%llu B, dropped=%llu B\n", a->label,
                               (unsigned long long)a->submitted, (unsigned long long)a->dropped);
    }
    if (p.hud) {
        hud_out_close();
        fprintf(stderr, "HUD frames=%ld\n", hud_out_frames());
    }
    fprintf(stderr, "RESULT %s: video packets=%u, viewer units=%u, viewer drops=%u, capture=%zu bytes\n",
            result, p.frames, p.displayed, p.dropped, p.recorded);
    return !strcmp(result, "VIDEO_OK") || !strcmp(result, "STOPPED") ||
           !strcmp(result, "USER_EXIT") ? 0 : 1;

usage:
    fprintf(stderr, "usage: carlife-probe --usb BUS-PORT | --stdio\n"
                    "       [--major 1|2] [--seconds 0..300 (0: no limit)] [--capture NEW.hvf]\n"
                    "       [--viewer PATH [--input /dev/input/filtered-keyboard0]] [--music-player PATH]\n"
                    "       [--prompt-player PATH] [--mic-device ALSA_DEVICE]\n"
                    "       [--watch-path PATH] [--idle-timeout SECONDS] [--volume-popup]\n"
                    "       [--hud | --hud-bus ADDRESS] [--button-port PORT]\n");
    return 2;
}
