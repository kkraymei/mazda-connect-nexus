/* SPDX-License-Identifier: AGPL-3.0-or-later
 * See dmsdp.h. */
#include "dmsdp.h"
#include "hc_crypto.h"
#include "hc_json.h"
#include "nearby.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { CS_NONE, CS_PLAIN, CS_ENCRYPTED, CS_CLOSED };
#define KA_INTERVAL 1000
#define KA_MAX_MISSES 10
#define MAX_HEADERS 64

static void note(dm_session *d, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void note(dm_session *d, const char *fmt, ...)
{
    char t[1200]; va_list ap;
    if (!d->io.note) return;
    va_start(ap, fmt); vsnprintf(t, sizeof t, fmt, ap); va_end(ap);
    d->io.note(d->io.ctx, t);
}

static int fail(dm_session *d, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int fail(dm_session *d, const char *fmt, ...)
{
    va_list ap;
    if (d->failed) return -1;
    va_start(ap, fmt); vsnprintf(d->fail, sizeof d->fail, fmt, ap); va_end(ap);
    d->failed = 1;
    note(d, "DMSDP failed: %s", d->fail);
    return -1;
}

int dm_init(dm_session *d, const dm_config *c, const uint8_t key[16], unsigned control_port,
            hc_rand_fn rnd, void *rctx, const dm_io *io)
{
    memset(d, 0, sizeof *d);
    d->c = *c; memcpy(d->key, key, 16); d->rnd = rnd; d->rctx = rctx; d->io = *io;
    d->control_port = control_port; d->cseq = 1; d->ka_next = -1; d->display_port = 0;
    d->nav_granted = -1;   /* (13.2) */
    return control_port && control_port <= 0xffff ? 0 : -1;
}

void dm_wipe(dm_session *d) { hc_wipe(d, sizeof *d); }

/* ---- business-20 session frames -------------------------------------------------------- */
static void session_send(dm_session *d, uint32_t module, const uint8_t *payload, size_t n)
{
    uint8_t out[64]; nb_buf b; uint16_t crc;
    nb_buf_init(&b, out, sizeof out);
    nb_put(&b, "\x7f", 1); nb_ea(&b, module); nb_ea(&b, (uint32_t)n); nb_put(&b, payload, n);
    crc = nb_crc16_arc(out, b.len);
    out[b.len++] = (uint8_t)crc; out[b.len++] = (uint8_t)(crc >> 8);
    d->io.send(d->io.ctx, DM_CH_SESSION, out, b.len);
}

int dm_session_feed(dm_session *d, const uint8_t *p, size_t n)
{
    if (d->failed) return -1;
    if (d->shave + n > sizeof d->sbuf) return fail(d, "business-20 input larger than expected");
    memcpy(d->sbuf + d->shave, p, n); d->shave += n;
    for (;;) {
        uint32_t module, len; int a, b; size_t pos;
        if (!d->shave) return 0;
        if (d->sbuf[0] != 0x7f) return fail(d, "business-20 frame does not start with 7F");
        a = nb_ea_decode(d->sbuf + 1, d->shave - 1, &module);
        if (a < 0) return fail(d, "business-20 frame: bad module");
        if (a == 0) return 0;
        b = nb_ea_decode(d->sbuf + 1 + a, d->shave - 1 - (size_t)a, &len);
        if (b < 0) return fail(d, "business-20 frame: bad length");
        if (b == 0) return 0;
        pos = 1 + (size_t)a + (size_t)b;
        if (len > sizeof d->sbuf - pos - 2) return fail(d, "business-20 frame of %u bytes", len);
        if (d->shave < pos + len + 2) return 0;
        if (nb_crc16_arc(d->sbuf, pos + len) != (uint16_t)(d->sbuf[pos + len] | d->sbuf[pos + len + 1] << 8))
            return fail(d, "business-20 frame CRC");
        {
            char h[2 * 64 + 1]; nb_hex(d->sbuf + pos, len > 64 ? 64 : len, 0, h);
            note(d, "business-20 rx module %u, %u bytes: %s", module, len, h);
        }
        if (module != 1 || len != 16 || d->sbuf[pos] != 0)
            return fail(d, "business-20 negotiation not in the known form (module %u, %u bytes)", module, len);
        {
            uint8_t r[16] = { 0 };
            r[1] = (uint8_t)(d->control_port >> 8); r[2] = (uint8_t)d->control_port;
            session_send(d, 1, r, 16);
            d->negotiations++;
            note(d, "business-20 negotiation answered: control connection on TCP %u", d->control_port);
        }
        memmove(d->sbuf, d->sbuf + pos + len + 2, d->shave - pos - len - 2);
        d->shave -= pos + len + 2;
    }
}

/* ---- control frames and text messages -------------------------------------------------- */
static void control_send(dm_session *d, int encrypted, const uint8_t *payload, size_t n)
{
    static uint8_t out[3 + 16 + 65536];
    size_t len = encrypted ? 16 + n : n;
    if (!n || len > 0xffff) return;
    out[0] = encrypted ? 0xab : 0x00; out[1] = (uint8_t)(len >> 8); out[2] = (uint8_t)len;
    if (encrypted) {
        if (d->rnd(d->rctx, out + 3, 16) || hc_aes_ctr(d->key, out + 3, payload, n, out + 19)) return;
    } else memcpy(out + 3, payload, n);
    d->io.send(d->io.ctx, DM_CH_CONTROL, out, 3 + len);
}

typedef struct { const char *name; size_t nl; const char *val; size_t vl; } hdr;
typedef struct {
    char start[256]; hdr h[MAX_HEADERS]; int nh, dup;
    const uint8_t *body; size_t bodyn;
    char text[8192];       /* NUL-terminated copy of the header part */
} msg;

/* length of the first line (no CR/LF) */
static size_t first_line(const uint8_t *p, size_t n) { size_t i = 0; while (i < n && p[i] != '\r' && p[i] != '\n') i++; return i; }

static int looks_like_text(const uint8_t *p, size_t n)
{
    size_t e = first_line(p, n), i, tok = 0, k;
    if (!e) return 0;
    for (i = 0; i < e; i++) if (p[i] < 0x20 || p[i] > 0x7e) return 0;
    if (e >= 10 && !memcmp(p, "DMSDP/1.0 ", 10)) return 1;
    for (k = 0; k < e && p[k] != ' '; k++) if (!((p[k] >= 'A' && p[k] <= 'Z') || p[k] == '_')) return 0;
    if (!k) return 0;
    for (i = 0; i < e; i++) if (p[i] == ' ') tok++;
    if (tok < 2) return 0;
    for (i = e; i > 0 && p[i - 1] != ' '; i--) ;
    return e - i >= 6 && !memcmp(p + i, "DMSDP/", 6);
}

static int parse_msg(const uint8_t *p, size_t n, msg *m)
{
    size_t he = (size_t)-1, bs = 0, i, k, hlen;
    char *line, *save;
    memset(m, 0, sizeof *m);
    for (i = 0; i + 3 < n; i++) if (p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' && p[i + 3] == '\n') { he = i; bs = i + 4; break; }
    if (he == (size_t)-1) for (i = 0; i + 1 < n; i++) if (p[i] == '\n' && p[i + 1] == '\n') { he = i; bs = i + 2; break; }
    if (he == (size_t)-1) {
        if (!memchr(p, '\n', n)) { he = n; bs = n; }
        else if (p[n - 1] == '\n') { he = n >= 2 && p[n - 2] == '\r' ? n - 2 : n - 1; bs = n; }
        else return -1;
    }
    if (he >= sizeof m->text) return -1;
    for (i = 0; i < he; i++) if (p[i] & 0x80 || !p[i]) return -1;
    memcpy(m->text, p, he); m->text[he] = 0;
    m->body = p + bs; m->bodyn = n - bs;
    line = strtok_r(m->text, "\n", &save);
    if (!line) return -1;
    hlen = strlen(line); if (hlen && line[hlen - 1] == '\r') line[--hlen] = 0;
    snprintf(m->start, sizeof m->start, "%s", line);
    while ((line = strtok_r(NULL, "\n", &save))) {
        char *c, *v, *e; size_t ln = strlen(line);
        if (ln && line[ln - 1] == '\r') line[--ln] = 0;
        if (!ln) continue;
        if (!(c = strchr(line, ':'))) return -1;
        if (m->nh == MAX_HEADERS) return -1;
        *c = 0; v = c + 1;
        while (*line && (unsigned char)*line <= ' ') line++;
        e = c; while (e > line && (unsigned char)e[-1] <= ' ') *--e = 0;
        while (*v && (unsigned char)*v <= ' ') v++;
        e = v + strlen(v); while (e > v && (unsigned char)e[-1] <= ' ') *--e = 0;
        for (k = 0; k < (size_t)m->nh; k++) if (!strcasecmp(m->h[k].name, line)) m->dup = 1;
        m->h[m->nh].name = line; m->h[m->nh].nl = strlen(line);
        m->h[m->nh].val = v; m->h[m->nh].vl = strlen(v);
        m->nh++;
    }
    return 0;
}

static const char *H(const msg *m, const char *name)
{
    int i;
    for (i = 0; i < m->nh; i++) if (!strcasecmp(m->h[i].name, name)) return m->h[i].val;
    return NULL;
}

static int decimal(const char *s) { return s && *s && strspn(s, "0123456789") == strlen(s); }

static int content_length_ok(const msg *m)
{
    const char *cl = H(m, "Content-Length");
    if (!cl) return m->bodyn == 0;
    return decimal(cl) && strlen(cl) <= 9 && (size_t)atol(cl) == m->bodyn;
}

/* "START\r\nName: value\r\n...\r\n" from alternating name/value pairs */
static size_t text_msg(char *out, size_t cap, const char *start, const char *const *hv)
{
    size_t o = (size_t)snprintf(out, cap, "%s\r\n", start);
    for (; hv && hv[0]; hv += 2) o += (size_t)snprintf(out + o, cap - o, "%s: %s\r\n", hv[0], hv[1]);
    o += (size_t)snprintf(out + o, cap - o, "\r\n");
    return o < cap ? o : 0;
}

static void send_text(dm_session *d, const char *t, size_t n) { control_send(d, d->cstate == CS_ENCRYPTED, (const uint8_t *)t, n); }

static void send_request(dm_session *d, const char *method, const char *const *hv)
{
    char t[1024], start[64], cs[16]; const char *all[2 * 16 + 3]; int k = 0;
    snprintf(start, sizeof start, "%s * DMSDP/1.0", method);
    for (; hv && hv[0] && k < 2 * 15; hv += 2) { all[k++] = hv[0]; all[k++] = hv[1]; }
    snprintf(cs, sizeof cs, "%d", d->cseq++);
    all[k++] = "CSeq"; all[k++] = cs; all[k] = NULL;
    send_text(d, t, text_msg(t, sizeof t, start, all));
}

void dm_control_connected(dm_session *d, long long now_ms)
{
    char kr[16];
    const char *hv[] = { "CryptoVer", "1", "CryptoAbility", "222", "CryptoAlg", "aes128-ctr",
                         "UdpKA", d->c.udp_ka ? "1" : "0", "KaRetry", kr, "LowDelay", "1", NULL };
    (void)now_ms;
    snprintf(kr, sizeof kr, "%d", d->c.ka_retry);
    if (d->cstate != CS_NONE) { note(d, "a second control connection: ignored"); return; }
    d->cstate = CS_PLAIN;
    send_request(d, "OPTIONS", hv);
    note(d, "control connection: OPTIONS sent (plaintext)");
}

static void mic_stop(dm_session *d, const char *why);   /* (13) */

void dm_control_closed(dm_session *d)
{
    if (d->cstate != CS_CLOSED) note(d, "control connection closed%s", d->chave ? " (a partial frame left)" : "");
    d->cstate = CS_CLOSED; d->ka_next = -1;
    mic_stop(d, "control connection closed");
}

/* the text of a message for the log: start line and headers, CRLF shown as " | " */
static void log_msg(dm_session *d, const char *dir, const uint8_t *p, size_t n)
{
    char t[1000]; size_t i, o = 0;
    for (i = 0; i < n && o < sizeof t - 8; i++) {
        if (p[i] == '\r') continue;
        if (p[i] == '\n') { if (o >= 3 && !memcmp(t + o - 3, " | ", 3)) continue; memcpy(t + o, " | ", 3); o += 3; }
        else if (p[i] >= 0x20 && p[i] < 0x7f) t[o++] = (char)p[i];
        else o += (size_t)sprintf(t + o, "\\x%02x", p[i]);
    }
    t[o] = 0;
    note(d, "%s %zu bytes: %s%s", dir, n, t, i < n ? " ..." : "");
}

/* ---- device records ------------------------------------------------------------------ */
static void send_device(dm_session *d, uint32_t cmd, const char *json, size_t jn)
{
    static uint8_t rec[11 + 5 + 4096]; nb_buf b; uint8_t eh[8]; size_t en;
    nb_buf_init(&b, eh, sizeof eh); nb_ea(&b, cmd); en = b.len;
    if (11 + en + jn > sizeof rec) return;
    rec[0] = '$';
    rec[1] = 0; rec[2] = 0; rec[3] = 0; rec[4] = 3;
    rec[5] = rec[6] = rec[7] = rec[8] = 0xff;
    rec[9] = (uint8_t)((en + jn) >> 8); rec[10] = (uint8_t)(en + jn);
    memcpy(rec + 11, eh, en); memcpy(rec + 11 + en, json, jn);
    control_send(d, 1, rec, 11 + en + jn);
}

int dm_send_record(dm_session *d, uint32_t module, int32_t type, const uint8_t *data, size_t n)
{
    static uint8_t rec[11 + 65000];
    if (d->cstate != CS_ENCRYPTED || !n || n > sizeof rec - 11) return -1;
    rec[0] = '$';
    rec[1] = (uint8_t)(module >> 24); rec[2] = (uint8_t)(module >> 16); rec[3] = (uint8_t)(module >> 8); rec[4] = (uint8_t)module;
    rec[5] = (uint8_t)((uint32_t)type >> 24); rec[6] = (uint8_t)((uint32_t)type >> 16); rec[7] = (uint8_t)((uint32_t)type >> 8); rec[8] = (uint8_t)type;
    rec[9] = (uint8_t)(n >> 8); rec[10] = (uint8_t)n;
    memcpy(rec + 11, data, n);
    control_send(d, 1, rec, 11 + n);
    return 0;
}

#define Q(s) do { o = hj_quote(j, o, sizeof j, (s), strlen(s)); if (!o) return; } while (0)
#define A(...) do { o += (size_t)snprintf(j + o, sizeof j - o, __VA_ARGS__); if (o >= sizeof j) return; } while (0)

static void send_local_info(dm_session *d)
{
    char j[2048]; size_t o = 0; const dm_config *c = &d->c;
    A("{\"deviceId\":"); Q(c->self_id);
    A(",\"deviceName\":"); Q(c->name);
    A(",\"deviceType\":4,\"bluetoothMac\":"); Q(c->bt);
    A(",\"btName\":"); Q(c->name);
    A(",\"localIp\":"); Q(c->local_ip);
    A(",\"remoteIp\":"); Q(c->phone_ip);
    A(",\"port\":-1,\"businessId\":1,\"properties\":{");
    if (c->display) {
        A("\"1005\":%d,\"1006\":%d,\"1012\":%d,\"1013\":%d,\"1011\":%d,\"1015\":%d,\"1014\":%d,",
          c->video_w, c->video_h, c->width, c->height, c->dpi, c->fps, c->codec);
        if (c->gop) A("\"1016\":%d,", c->gop);
        if (c->bitrate) A("\"1017\":%d,", c->bitrate);
    }
    if (c->mic) A("\"5002\":true,");   /* (13) as CarLink's car declares it, with its mic1 service */
    A("\"2003\":"); Q(c->model);
    A("}}");
    send_device(d, 101, j, o);
    note(d, "device info 101 sent: %s", j);
}

static void send_display_service(dm_session *d)
{
    char j[1024]; size_t o = 0; const dm_config *c = &d->c;
    A("{\"deviceId\":"); Q(c->self_id);
    A(",\"deviceName\":"); Q(c->name);
    A(",\"serviceType\":8,\"serviceId\":\"display1\",\"properties\":{\"4001\":%s,\"1009\":%d,\"1010\":%d},\"status\":{}}",
      c->density, c->width, c->height);
    send_device(d, 102, j, o);
    d->display_announced = 1;
    note(d, "display service 102 sent: %s", j);
}
/* (10.1) the speaker service: 2102 asks for AAC with two audio buses (music on bus 8, navigation
 * prompts on bus 0), the shape OpenHC found accepted (key order and string values matter) */
static void send_speaker_service(dm_session *d)
{
    char j[1024]; size_t o = 0; const dm_config *c = &d->c;
    A("{\"deviceId\":"); Q(c->self_id);
    A(",\"deviceName\":"); Q(c->name);
    A(",\"serviceType\":4,\"serviceId\":\"speaker1\",\"properties\":{\"2005\":\"\",\"2004\":\"\",\"2003\":\"\",\"2102\":");
    Q("{\"codecs\":[],\"currentVolume\":{\"a\":false},\"extendInfo\":{\"MultiAudioBusCap\":\"true\",\"MultiAudioBusPolicy\":\"8:4096:1\"},\"profiles\":[],\"soundEffect\":0}");
    A("},\"status\":{}}");
    send_device(d, 102, j, o);
    d->speaker_announced = 1;
    note(d, "speaker service 102 sent: %s", j);
}
/* (13) the microphone service: 48 kHz (the phone then asks for AAC, 48 kHz stereo) */
static void send_mic_service(dm_session *d)
{
    char j[1024]; size_t o = 0; const dm_config *c = &d->c;
    A("{\"deviceId\":"); Q(c->self_id);
    A(",\"deviceName\":"); Q(c->name);
    A(",\"serviceId\":\"mic1\",\"serviceType\":2,\"properties\":{\"2003\":\"48000\",\"2004\":\"1\",\"2005\":\"12\"},\"status\":{}}");
    send_device(d, 102, j, o);
    d->mic_announced = 1;
    note(d, "mic service 102 sent: %s", j);
}
/* (14.5) phone calls over HiCar (as CarLink announces them): modemMic 256 / modemSpeaker 512; their
 * data sessions then come as ServiceType 9 / 10, set up as mic1 / speaker1 */
static void send_modem_service(dm_session *d, int speaker)
{
    char j[1024]; size_t o = 0; const dm_config *c = &d->c;
    A("{\"deviceId\":"); Q(c->self_id);
    A(",\"deviceName\":"); Q(c->name);
    A(",\"serviceId\":\"%s\",\"serviceType\":%d,\"properties\":{\"2003\":\"%s\",\"2004\":\"1\",\"2005\":\"12\"},\"status\":{}}",
      speaker ? "modemSpeaker" : "modemMic", speaker ? 512 : 256, speaker ? "48000,44100,16000,8000" : "48000");
    send_device(d, 102, j, o);
    if (speaker) d->modem_speaker_announced = 1; else d->modem_mic_announced = 1;
    note(d, "%s service 102 sent: %s", speaker ? "modemSpeaker" : "modemMic", j);
}
/* 14.2: our display1's status (device command 103: BE32 action, then the service), e.g. 203 when
 * HiCar is shown again after the phone's 202 (back to the car) */
void dm_display_status(dm_session *d, int action)
{
    char j[512]; size_t o = 0; uint8_t body[4 + 512]; const dm_config *c = &d->c;
    A("{\"serviceType\":8,\"serviceId\":\"display1\",\"deviceId\":"); Q(c->self_id);
    A(",\"properties\":{\"1009\":%d,\"1010\":%d},\"status\":{}}", c->width, c->height);
    body[0] = (uint8_t)(action >> 24); body[1] = (uint8_t)(action >> 16); body[2] = (uint8_t)(action >> 8); body[3] = (uint8_t)action;
    memcpy(body + 4, j, o);
    send_device(d, 103, (const char *)body, 4 + o);
    note(d, "display status 103 sent: action %d %s", action, j);
}

#undef Q
#undef A

static int be32(const uint8_t *p) { return (int)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]); }

/* a JSON body for the log, truncated */
static void json_note(dm_session *d, const char *what, const uint8_t *p, size_t n)
{
    note(d, "%s (%zu bytes): %.*s%s", what, n, (int)(n > 900 ? 900 : n), (const char *)p, n > 900 ? " ..." : "");
}

/* (14.5) the bytes contain s (memmem is a GNU extension the unit's gcc 4.9 does not declare) */
static int has_text(const uint8_t *p, size_t n, const char *s)
{
    size_t k = strlen(s), i;
    for (i = 0; k && i + k <= n; i++) if (!memcmp(p + i, s, k)) return 1;
    return 0;
}

static int device_record(dm_session *d, uint32_t module, int32_t type, const uint8_t *p, size_t n)
{
    uint32_t cmd; int k;
    if (type == -1 && (module == 3 || module == 5)) {
        if (!n || (k = nb_ea_decode(p, n, &cmd)) <= 0) return fail(d, "device record %u: bad command", module);
        p += k; n -= (size_t)k;
    } else if (module == 4) {   /* (10.1) audio focus: type 1-4 want (usage as ASCII), 5 release, 14-16 JSON */
        size_t i; int text = n > 0;
        for (i = 0; i < n; i++) if (p[i] < 0x20 || p[i] > 0x7e) text = 0;
        d->audio_focus++;
        if (text) note(d, "AUDIO FOCUS message type %d: %.*s", type, (int)(n > 300 ? 300 : n), (const char *)p);
        else { char h[2 * 48 + 1]; nb_hex(p, n > 48 ? 48 : n, 0, h); note(d, "AUDIO FOCUS message type %d, %zu bytes: %s", type, n, h); }
        return 0;
    } else if (module == 1 && (type == 17 || type == 503) && n < 1024 && (d->c.nav_mask & 4)) {
        hj *obj = hj_parse((const char *)p, n);
        if (obj) {
            hj *cmd = hj_get_exact(obj, type == 17 ? "cmdId" : "navFocus");
            if (cmd && cmd->t == HJ_STR && cmd->slen == strlen(cmd->s)) {
                int port;
                if (type == 17 && !strcmp(cmd->s,"5") && d->nav_granted == 1 &&
                    !hj_int(hj_get_exact(obj,"port"), &port) && port >= 1024 && port <= 65535) {
                    d->nav_port = port;
                    note(d,"NAV socket offered port %d",port);
                }
                if (type == 503) {
                    if (!strcmp(cmd->s,"HICAR_STOP")) d->nav_stopped = 1;
                    if (!strcmp(cmd->s,"HICAR")) d->nav_stopped = 0;
                    note(d,"NAV focus %s",cmd->s);
                }
            }
            hj_free(obj);
        }
        return 0;
    } else if (module == 1 && type == 523 && n > 0 && n < 400 && has_text(p, n, "\"virtualModem\"") && has_text(p, n, "\"capability\"")) {
        /* (14.5) APK 14.2.0.400 ua/c (BluetoothCallImpl): the phone asks whether calls may go over HiCar;
         * errorCode 100000 = supported (anything else: the call stays on the phone / Bluetooth),
         * data.showCallUI 1 = HiCar shows the call screen */
        static const char yes[] = "{\"service\":\"virtualModem\",\"subService\":\"capability\",\"errorCode\":100000,\"command\":0,\"data\":{\"showCallUI\":1}}";
        static const char no[] = "{\"service\":\"virtualModem\",\"subService\":\"capability\",\"errorCode\":100003,\"command\":0,\"data\":{\"showCallUI\":1}}";
        const char *a = d->c.modem && d->c.mic ? yes : no;
        d->modem_queries++;
        note(d, "CALLS: the phone asks for the virtual modem (%.*s); answered %s", (int)n, (const char *)p, a == yes ? "SUPPORTED (100000)" : "not supported (100003)");
        if (dm_send_record(d, 1, 523, (const uint8_t *)a, strlen(a))) note(d, "CALLS: the answer could not be sent");
        return 0;
    } else if (module == 1 && (type == 504 || type == 505) && n > 0 && n < 200) {   /* (12.6) call / voice state */
        char t[200], *v; const char *key = type == 504 ? "\"callState\"" : "\"voiceState\"";
        memcpy(t, p, n); t[n] = 0;
        if ((v = strstr(t, key))) {
            v += strlen(key);
            while (*v == ' ' || *v == ':') v++;
            if (type == 504) d->call_state = atoi(v); else d->voice_state = atoi(v);
        }
        d->state_records++;
        note(d, "PHONE STATE %s (call %d, voice %d)", t, d->call_state, d->voice_state);
        return 0;
    } else if (module == 1 && type == 514) {   /* (13.2) the answer to our RequestAAData */
        char t[600]; size_t m = n < sizeof t - 1 ? n : sizeof t - 1;
        hj *obj = n <= 4096 ? hj_parse((const char *)p,n) : NULL;
        hj *answer = hj_get_exact(obj,"ResponseAAData");
        hj *grant = hj_get_exact(answer && answer->t==HJ_OBJ ? answer : obj,"NAVIGATION");
        memcpy(t, p, m); t[m] = 0;
        d->nav_answers++;
        d->nav_granted = !grant ? -1 :
            (grant->t==HJ_BOOL && grant->b) || (grant->t==HJ_NUM && grant->integral && grant->ival==1);
        hj_free(obj);
        note(d, "NAV META answer %d: %s (navigation %s)", d->nav_answers, t, d->nav_granted < 0 ? "not named" : d->nav_granted ? "GRANTED" : "refused");
        return 0;
    } else if (module == 1 && type == 527) {   /* (13.2) navigation metadata: {"type":"update|remove",...,"navData":{...}} */
        d->nav_records++;
        if (d->nav_records <= 20 || d->nav_records % 50 == 0)
            note(d, "NAV DATA %d, %zu bytes: %.*s%s", d->nav_records, n, (int)(n > 600 ? 600 : n), (const char *)p, n > 600 ? " ..." : "");
        if (d->io.nav) d->io.nav(d->io.ctx, p, n);
        return 0;
    } else {
        size_t i; int text = n > 0;
        for (i = 0; i < n; i++) if (p[i] < 0x20 || p[i] > 0x7e) { if (p[i] < 0x80) text = 0; }
        if (module == 1 && text)   /* (13.2) the phone's JSON records, whole (up to 900 bytes) */
            note(d, "device record module 1 type %d, %zu bytes: %.*s%s (not handled)", type, n, (int)(n > 900 ? 900 : n), (const char *)p, n > 900 ? " ..." : "");
        else {
            char h[2 * 48 + 1]; nb_hex(p, n > 48 ? 48 : n, 0, h);
            note(d, "device record module %u type %d, %zu bytes: %s%s (not handled)", module, type, n, h, n > 48 ? " ..." : "");
        }
        return 0;
    }
    if (module == 5) {
        uint32_t port;
        if (cmd == 101 && (k = nb_ea_decode(p, n, &port)) > 0 && (size_t)k == n && port >= 1 && port <= 0xffff) {
            d->display_port = (int)port;
            note(d, "PHONE OFFERS HISIGHT (screen projection) on TCP %u: the next stage (not in this probe)", port);
        } else {
            char h[2 * 48 + 1]; nb_hex(p, n > 48 ? 48 : n, 0, h);
            note(d, "display record command %u, %zu bytes: %s (not handled)", cmd, n, h);
        }
        return 0;
    }
    switch (cmd) {
    case 101: {
        hj *j = hj_parse((const char *)p, n); const hj *id = hj_get_exact(j, "deviceId"), *ty = hj_get_exact(j, "deviceType");
        const hj *nm = hj_get_exact(j, "deviceName"); int t;
        json_note(d, "phone device info 101", p, n);
        if (!j || j->t != HJ_OBJ || !id || id->t != HJ_STR || !id->slen || hj_int(ty, &t)) { hj_free(j); return fail(d, "device info 101 malformed"); }
        if (d->peer_id[0] && strcmp(d->peer_id, id->s)) { hj_free(j); return fail(d, "the phone's deviceId changed"); }
        snprintf(d->peer_id, sizeof d->peer_id, "%s", id->s);
        if (nm && nm->t == HJ_STR) snprintf(d->peer_name, sizeof d->peer_name, "%s", nm->s);
        hj_free(j);
        d->peer_info++;
        if (!d->local_info_sent) { d->local_info_sent = 1; send_local_info(d); }
        return 0;
    }
    case 102: json_note(d, "phone service info 102", p, n); return 0;
    case 103:
        if (n <= 4) return fail(d, "service status 103 too short");
        note(d, "phone service status 103: action %d", be32(p));
        json_note(d, "  service", p + 4, n - 4);
        /* 14.2: action 202 on display1 = the car icon in HiCar's launcher ("back to the car"; seen on
         * the car in run 025, one per tap; CarLink treats it as open-the-car's-menu, 203 = resume) */
        if (be32(p) == 202) {
            hj *j = hj_parse((const char *)p + 4, n - 4); const hj *sid = hj_get_exact(j, "serviceId");
            if (sid && sid->t == HJ_STR && !strcmp(sid->s, "display1")) { d->return_to_car++; note(d, "RETURN TO CAR (%d): the car icon in HiCar was chosen", d->return_to_car); }
            hj_free(j);
        }
        return 0;
    case 104: {
        if (n != 4) return fail(d, "service request 104 is %zu bytes, not 4", n);
        d->services_requested++;
        d->services_mask = (uint32_t)be32(p);
        note(d, "phone requests services, mask 0x%08lx%s", d->services_mask,
             d->services_mask & 8 ? (d->c.display ? " (display: answering)" : " (display: not declared)") : "");
        if ((d->services_mask & 8) && d->c.display) send_display_service(d);
        if ((d->services_mask & 4) && d->c.speaker) send_speaker_service(d);
        if (d->services_mask & 2) {
            if (d->c.mic) send_mic_service(d);
            else note(d, "the phone asks for a microphone (bit 2): not declared (mic=0)");
        }
        if (d->services_mask & 768) {   /* (14.5) calls over HiCar */
            if (d->c.modem && d->c.mic) {
                if (d->services_mask & 256) send_modem_service(d, 0);
                if (d->services_mask & 512) send_modem_service(d, 1);
            } else note(d, "the phone asks for the call services (modemMic 256 / modemSpeaker 512): not declared (modem=0)");
        }
        return 0;
    }
    case 105:
        if (n != 4) return fail(d, "disconnect type 105 is %zu bytes, not 4", n);
        note(d, "phone disconnect type 105: %d", be32(p));
        return 0;
    default: {
        char h[2 * 48 + 1]; nb_hex(p, n > 48 ? 48 : n, 0, h);
        note(d, "device command %u, %zu bytes: %s%s (not handled)", cmd, n, h, n > 48 ? " ..." : "");
        return 0;
    }
    }
}

/* ---- (10.1) the speaker's data session (the simple flow, on the encrypted control connection) ---- */
static int session_id_ok(const char *s)
{
    size_t n;
    if (!s) return 0;
    if (*s == '-') s++;
    n = strlen(s);
    return n >= 1 && n <= 19 && strspn(s, "0123456789") == n;
}

/* msdp_trigger_method from the body (a "name: value" line), else from a header */
static void trigger_of(const msg *m, char *out, size_t cap)
{
    char b[512]; size_t n = m->bodyn < sizeof b - 1 ? m->bodyn : sizeof b - 1; char *line, *save;
    out[0] = 0;
    memcpy(b, m->body, n); b[n] = 0;
    for (line = strtok_r(b, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *c = strchr(line, ':'), *v, *e;
        if (!c) continue;
        *c = 0;
        while (*line == ' ' || *line == '\t') line++;
        e = c; while (e > line && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
        if (strcasecmp(line, "msdp_trigger_method")) continue;
        v = c + 1; while (*v == ' ' || *v == '\t') v++;
        e = v + strlen(v); while (e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
        snprintf(out, cap, "%s", v);
        return;
    }
    if (H(m, "msdp_trigger_method")) snprintf(out, cap, "%s", H(m, "msdp_trigger_method"));
}

static void speaker_reply(dm_session *d, const char *nm, const char *ty, const char *sid, const char *cs)
{
    char t[256]; const char *hv[] = { "ServiceID", nm, "ServiceType", ty, "DataSessionID", sid, "CSeq", cs, NULL };
    send_text(d, t, text_msg(t, sizeof t, "DMSDP/1.0 200 OK", hv));
}

static int speaker_request(dm_session *d, const msg *m, const char *nm, const char *ty)
{
    int modem = !strcmp(nm, "modemSpeaker");
    char trig[40]; const char *cs = H(m, "CSeq"), *sid = H(m, "DataSessionID");
    if (strncmp(m->start, "SET_PARAMETER ", 14)) { note(d, "speaker %s not handled (no answer)", m->start); return 0; }
    if (!decimal(cs) || strlen(cs) > 9) { note(d, "speaker message without a valid CSeq: no answer"); return 0; }
    trigger_of(m, trig, sizeof trig);
    if (!strcasecmp(trig, "OPTIONS")) {
        char t[600], cseq[16], tr[64], port[12];
        const char *simple = H(m, "Simple");
        if (!session_id_ok(sid)) { note(d, "speaker trigger without a valid DataSessionID: no answer"); return 0; }
        if (!simple || strcmp(simple, "1")) { note(d, "speaker trigger asks for the non-simple flow (Simple=%s): no answer", simple ? simple : "-"); return 0; }
        speaker_reply(d, nm, ty, sid, cs);
        d->audio_triggers++;
        if (modem) d->modem_speaker_triggers++;
        if (d->io.audio) d->io.audio(d->io.ctx, 1);
        snprintf(d->audio_session, sizeof d->audio_session, "%s", sid);
        snprintf(d->audio_para, sizeof d->audio_para, "%s", H(m, "ParaAudio") ? H(m, "ParaAudio") : "");
        snprintf(cseq, sizeof cseq, "%d", d->audio_setup_cseq = d->cseq++);
        snprintf(port, sizeof port, "%u", d->c.audio_port);
        snprintf(tr, sizeof tr, "RTP/AVP/UDP;unicast;client_port=%s--1", port);
        {
            const char *udp[] = { "ServiceID", nm, "ServiceType", ty, "DataSessionID", sid, "CSeq", cseq, "Simple", "1",
                "CryptoVer", "1", "CryptoAbility", "222", "CryptoAlg", "aes128-ctr", "Fillp", "0", "Codec", d->c.audio_pcm ? "0" : "1", "Transport", tr, NULL };
            const char *tcp[] = { "ServiceID", nm, "ServiceType", ty, "DataSessionID", sid, "CSeq", cseq, "Simple", "1",
                "CryptoVer", "1", "CryptoAbility", "222", "CryptoAlg", "aes128-ctr", "Fillp", "0", "TCP", "1", "Codec", d->c.audio_pcm ? "0" : "1", "Transport", tr, NULL };
            send_text(d, t, text_msg(t, sizeof t, "SETUP * DMSDP/1.0", d->c.audio_udp ? udp : tcp));
        }
        d->audio_setups++;
        note(d, "AUDIO%s: the phone wants to play (data session %s, %s); 200 and SETUP sent (%s to port %u, %s)", modem ? " (CALL, modemSpeaker)" : "", sid,
             d->audio_para[0] ? d->audio_para : "no ParaAudio", d->c.audio_udp ? "UDP" : "TCP", d->c.audio_port, d->c.audio_pcm ? "PCM, Codec 0" : "AAC, Codec 1");
        return 0;
    }
    if (!strcasecmp(trig, "TEARDOWN") || !strcasecmp(trig, "CLOSE")) {
        if (!session_id_ok(sid)) { note(d, "speaker teardown without a valid DataSessionID: no answer"); return 0; }
        speaker_reply(d, nm, ty, sid, cs);
        d->audio_teardowns++;
        if (d->io.audio) d->io.audio(d->io.ctx, 2);
        note(d, "AUDIO%s: the phone ended data session %s (%s), 200 sent", modem ? " (CALL)" : "", sid, trig);
        return 0;
    }
    if (!trig[0] && H(m, "AudioParameter")) {
        speaker_reply(d, nm, ty, session_id_ok(sid) ? sid : d->audio_session[0] ? d->audio_session : "0", cs);
        note(d, "AUDIO: parameters %s, 200 sent", H(m, "AudioParameter"));
        return 0;
    }
    note(d, "speaker message with trigger \"%s\" not handled (no answer)", trig);
    return 0;
}

/* ---- (13) the microphone's data session (the phone receives; the car sends) ---------------- */
enum { MP_IDLE, MP_CRYPTO, MP_SETUP, MP_PLAY, MP_ON };

/* 200 OK with ServiceID mic1 / ServiceType 2 / DataSessionID / CSeq and one optional header */
static void mic_reply(dm_session *d, const char *nm, const char *ty, const char *sid, const char *cs, const char *name, const char *val)
{
    char t[512]; const char *hv[] = { "ServiceID", nm, "ServiceType", ty, "DataSessionID", sid, "CSeq", cs, name, val, NULL };
    send_text(d, t, text_msg(t, sizeof t, "DMSDP/1.0 200 OK", hv));
}

static void mic_stop(dm_session *d, const char *why)
{
    int was = d->mic_on;
    if (d->mic_phase == MP_IDLE && !was) return;
    d->mic_phase = MP_IDLE; d->mic_on = 0;
    d->mic_stops++;
    note(d, "MIC: data session %s ended (%s)%s", d->mic_session[0] ? d->mic_session : "-", why, was ? ": stop sending" : "");
    if (was && d->io.mic) d->io.mic(d->io.ctx, 2, 0);
}

static int mic_request(dm_session *d, const msg *m, const char *nm, const char *ty)
{
    char trig[40]; const char *cs = H(m, "CSeq"), *sid = H(m, "DataSessionID");
    trigger_of(m, trig, sizeof trig);
    if (!decimal(cs) || strlen(cs) > 9) { note(d, "mic message without a valid CSeq: no answer"); return 0; }
    if (!session_id_ok(sid)) { note(d, "mic message without a valid DataSessionID: no answer"); return 0; }
    if (!strncmp(m->start, "SET_PARAMETER ", 14) && !strcasecmp(trig, "OPTIONS")) {
        char t[700], cseq[16];
        if (d->mic_phase != MP_IDLE && strcmp(d->mic_session, sid)) mic_stop(d, "the phone opened another one");
        mic_reply(d, nm, ty, sid, cs, NULL, NULL);
        d->mic_triggers++;
        if (!strcmp(nm, "modemMic")) d->modem_mic_triggers++;
        snprintf(d->mic_session, sizeof d->mic_session, "%s", sid);
        snprintf(d->mic_name, sizeof d->mic_name, "%s", nm);
        snprintf(cseq, sizeof cseq, "%d", d->cseq++);
        {
            const char *hv[] = { "ServiceID", nm, "ServiceType", ty, "DataSessionID", sid, "CSeq", cseq,
                "Simple", "0", "CryptoVer", "1", "CryptoAbility", "222", "CryptoAlg", "aes128-ctr",
                "Fillp", "0", "TCP", "0", "Codec", "0", NULL };
            send_text(d, t, text_msg(t, sizeof t, "OPTIONS * DMSDP/1.0", hv));
        }
        d->mic_phase = MP_CRYPTO;
        note(d, "MIC: the phone wants the microphone (%s, data session %s); 200 and OPTIONS (crypto offer) sent", nm, sid);
        return 0;
    }
    if (!strncmp(m->start, "SET_PARAMETER ", 14) && (!strcasecmp(trig, "TEARDOWN") || !strcasecmp(trig, "CLOSE"))) {
        mic_reply(d, nm, ty, sid, cs, NULL, NULL);
        if (!strcmp(d->mic_session, sid)) mic_stop(d, trig);
        else note(d, "MIC: %s for data session %s, not ours (%s): 200 only", trig, sid, d->mic_session[0] ? d->mic_session : "-");
        return 0;
    }
    if (strcmp(d->mic_session, sid)) {
        /* a stale session: answered so that the phone does not wait, nothing changes */
        mic_reply(d, nm, ty, sid, cs, NULL, NULL);
        note(d, "MIC: %s for data session %s, ours is %s: 200 only", m->start, sid, d->mic_session[0] ? d->mic_session : "-");
        return 0;
    }
    if (!strncmp(m->start, "SET_PARAMETER ", 14) && H(m, "CryptoSwitch")) {
        const char *v = H(m, "CryptoVer"), *s = H(m, "CryptoSwitch"), *a = H(m, "CryptoAlg");
        mic_reply(d, nm, ty, sid, cs, "CryptoVer", "1");
        d->mic_crypto++;
        if (d->mic_phase == MP_CRYPTO) d->mic_phase = MP_SETUP;
        note(d, "MIC: crypto selected (CryptoVer %s, CryptoSwitch %s, %s), 200 sent%s", v ? v : "-", s, a ? a : "-",
             (!v || strcmp(v, "1") || strcmp(s, "222") || !a || strcmp(a, "aes128-ctr")) ? " (NOT the offer: logged only)" : "");
        return 0;
    }
    if (!strncmp(m->start, "SET_PARAMETER ", 14) && H(m, "AudioParameter")) {
        snprintf(d->mic_para, sizeof d->mic_para, "%s", H(m, "AudioParameter"));
        mic_reply(d, nm, ty, sid, cs, NULL, NULL);
        note(d, "MIC: format %s, 200 sent%s", d->mic_para,
             strstr(d->mic_para, "SampleRate=48000") && strstr(d->mic_para, "ChannelNum=2") ? "" : " (NOT 48 kHz stereo: sent anyway)");
        return 0;
    }
    if (!strncmp(m->start, "SETUP ", 6)) {
        const char *tr = H(m, "Transport"), *pre = "RTP/AVP/UDP;unicast;client_port=", *client;
        char t[600], reply[160]; unsigned port = 0;
        if (!tr || strncmp(tr, pre, strlen(pre))) { note(d, "MIC: SETUP without a UDP client_port (%s): no answer", tr ? tr : "-"); return 0; }
        client = tr + strlen(pre);
        port = (unsigned)strtoul(client, NULL, 10);
        if (!port || port > 65535) { note(d, "MIC: SETUP with client_port %s: no answer", client); return 0; }
        snprintf(reply, sizeof reply, "%s%s;server_port=%u--1", pre, client, d->c.audio_port);
        {
            const char *hv[] = { "ServiceID", nm, "ServiceType", ty, "DataSessionID", sid, "CSeq", cs, "Transport", reply, NULL };
            send_text(d, t, text_msg(t, sizeof t, "DMSDP/1.0 200 OK", hv));
        }
        if (d->mic_phase != MP_SETUP) note(d, "MIC: SETUP in phase %d (crypto not selected first): answered anyway", d->mic_phase);
        d->mic_port = port; d->mic_setups++;
        if (d->mic_phase < MP_PLAY) d->mic_phase = MP_PLAY;
        note(d, "MIC: SETUP, the phone listens on UDP %u; 200 sent (%s)", port, reply);
        return 0;
    }
    if (!strncmp(m->start, "PLAY ", 5)) {
        mic_reply(d, nm, ty, sid, cs, NULL, NULL);
        d->mic_plays++;
        if (!d->mic_port) { note(d, "MIC: PLAY before SETUP: 200 only"); return 0; }
        if (!d->mic_on) {
            d->mic_on = 1; d->mic_phase = MP_ON;
            note(d, "MIC ON: %s data session %s, sending to %s UDP %u", nm, sid, d->c.phone_ip, d->mic_port);
            if (d->io.mic) d->io.mic(d->io.ctx, 1, d->mic_port);
        }
        return 0;
    }
    if (!strncmp(m->start, "TEARDOWN ", 9)) { mic_reply(d, nm, ty, sid, cs, NULL, NULL); mic_stop(d, "TEARDOWN"); return 0; }
    if (!strncmp(m->start, "GET_PARAMETER ", 14)) { mic_reply(d, nm, ty, sid, cs, NULL, NULL); return 0; }
    note(d, "mic message %s (trigger \"%s\") not handled (no answer)", m->start, trig);
    return 0;
}

/* ---- incoming control payloads ---------------------------------------------------------- */
static int plain_payload(dm_session *d, const uint8_t *p, size_t n, long long now)
{
    msg m; const char *cs;
    if (n && p[0] == '$') return fail(d, "device record before encryption");
    log_msg(d, "control rx (plain)", p, n);
    if (parse_msg(p, n, &m)) return fail(d, "plaintext control message unreadable");
    if (!strncmp(m.start, "DMSDP/1.0", 9)) { note(d, "phone answered OPTIONS: %s", m.start); return 0; }
    if (strncmp(m.start, "SET_PARAMETER ", 14)) return fail(d, "unsupported plaintext request before encryption");
    if (m.dup || !content_length_ok(&m)) return fail(d, "encryption selection: duplicate headers or Content-Length");
    if (!H(&m, "CryptoVer") || strcmp(H(&m, "CryptoVer"), "1") || !H(&m, "CryptoSwitch") || strcmp(H(&m, "CryptoSwitch"), "222") ||
        !H(&m, "CryptoAlg") || strcmp(H(&m, "CryptoAlg"), "aes128-ctr"))
        return fail(d, "the phone selected an unsupported encryption");
    cs = H(&m, "CSeq");
    if (!decimal(cs)) return fail(d, "encryption selection without a valid CSeq");
    if (H(&m, "UdpKA") && !strcmp(H(&m, "UdpKA"), "1")) {
        d->peer_udp_ka = 1;
        note(d, "the phone chose UDP keep-alive (port %s), which this probe does not do: TCP keep-alive only",
             H(&m, "UdpKAport") ? H(&m, "UdpKAport") : "?");
    } else if (H(&m, "UdpKA") && strcmp(H(&m, "UdpKA"), "0")) return fail(d, "unsupported keep-alive choice");
    {
        char t[512], pf[8];
        const char *hv[] = { "CSeq", cs, "CryptoVer", "1", "CryptoSwitch", "222", "CryptoAlg", "aes128-ctr", "Platform", pf, NULL };
        snprintf(pf, sizeof pf, "%d", d->c.platform);
        send_text(d, t, text_msg(t, sizeof t, "DMSDP/1.0 200 OK", hv));   /* still plaintext */
    }
    d->cstate = CS_ENCRYPTED; d->encrypted = 1;
    d->ka_next = now + KA_INTERVAL;
    note(d, "ENCRYPTED: control connection switched to AES-128-CTR with the session key");
    return 0;
}

static int encrypted_payload(dm_session *d, const uint8_t *p, size_t n, long long now)
{
    msg m; const char *cs;
    (void)now;
    if (n && p[0] == '$') {
        size_t pos = 0;
        while (pos < n) {
            uint32_t module; int32_t type; size_t len;
            if (n - pos < 11 || p[pos] != '$') return fail(d, "device record header incomplete");
            module = (uint32_t)be32(p + pos + 1); type = be32(p + pos + 5);
            len = (size_t)p[pos + 9] << 8 | p[pos + 10];
            if (pos + 11 + len > n) return fail(d, "device record truncated");
            if (device_record(d, module, type, p + pos + 11, len)) return -1;
            pos += 11 + len;
        }
        return 0;
    }
    if (!looks_like_text(p, n) || parse_msg(p, n, &m)) {
        char h[2 * 32 + 1]; nb_hex(p, n > 32 ? 32 : n, 0, h);
        if (++d->unrecognized <= 3 || d->unrecognized % 100 == 0)
            note(d, "unrecognised encrypted payload #%d, %zu bytes: %s ...", d->unrecognized, n, h);
        return 0;
    }
    cs = H(&m, "CSeq");
    if (!strcmp(m.start, "GET_PARAMETER * DMSDP/1.0") && decimal(cs) && strspn(cs, "0") != strlen(cs) &&
        !m.bodyn && content_length_ok(&m) && !m.dup) {
        if (!d->peer_gets++) note(d, "first keep-alive from the phone (GET_PARAMETER); keep-alive running both ways");
        d->ka_alive = 1; d->ka_started = 1;
        return 0;
    }
    log_msg(d, "control rx", p, n);
    if (!strncmp(m.start, "SET_PARAMETER ", 14) && H(&m, "TimeServerPort") && H(&m, "TimeUsHigh") && H(&m, "TimeUsLow") &&
        decimal(cs) && content_length_ok(&m) && !m.dup) {
        char t[128]; const char *hv[] = { "CSeq", cs, NULL };
        send_text(d, t, text_msg(t, sizeof t, "DMSDP/1.0 200 OK", hv));
        d->time_syncs++;
        {   /* (13) the phone's clock (run 032: "TimeUsHigh: 157 | TimeUsLow: -1040993143", 32-bit halves
             * written as signed decimals), for the microphone's RTP time stamps */
            uint32_t hi = (uint32_t)strtoll(H(&m, "TimeUsHigh"), NULL, 10), lo = (uint32_t)strtoll(H(&m, "TimeUsLow"), NULL, 10);
            d->peer_time_us = (long long)((uint64_t)hi << 32 | lo);
            d->peer_time_at_ms = now; d->peer_time_set = 1;
            note(d, "the phone's clock: %lld us (our %lld ms)", d->peer_time_us, now);
        }
        note(d, "time sync answered (TimeServerPort %s)", H(&m, "TimeServerPort"));
        return 0;
    }
    if (!strncmp(m.start, "DMSDP/1.0 ", 10)) {
        if (d->audio_setup_cseq && decimal(cs) && atoi(cs) == d->audio_setup_cseq) {
            d->audio_setup_cseq = 0;
            if (!strncmp(m.start, "DMSDP/1.0 200", 13)) {
                d->audio_setup_ok++;
                note(d, "AUDIO SETUP ACCEPTED by the phone: its audio should now come to %s port %u", d->c.audio_udp ? "UDP" : "TCP", d->c.audio_port);
            } else note(d, "the phone answered the audio SETUP with \"%s\"", m.start);
            return 0;
        }
        note(d, "phone answer %s (CSeq %s)", m.start, cs ? cs : "-");
        return 0;
    }
    { const char *sid = H(&m, "ServiceID"); if (sid && !strcmp(sid, "speaker1")) return speaker_request(d, &m, "speaker1", "3"); }
    { const char *sid = H(&m, "ServiceID"); if (sid && !strcmp(sid, "mic1")) return mic_request(d, &m, "mic1", "2"); }
    {   /* (14.5) calls over HiCar: the same flows as speaker1 / mic1, as ServiceType 10 / 9 */
        const char *sid = H(&m, "ServiceID");
        if (sid && !strcmp(sid, "modemSpeaker")) return speaker_request(d, &m, "modemSpeaker", "10");
        if (sid && !strcmp(sid, "modemMic")) return mic_request(d, &m, "modemMic", "9");
    }
    note(d, "control message not handled: %s", m.start);
    return 0;
}

int dm_control_feed(dm_session *d, const uint8_t *p, size_t n, long long now_ms)
{
    if (d->failed) return -1;
    if (d->cstate != CS_PLAIN && d->cstate != CS_ENCRYPTED) return fail(d, "control data in state %d", d->cstate);
    if (d->chave + n > sizeof d->cbuf) return fail(d, "control input buffer full");
    memcpy(d->cbuf + d->chave, p, n); d->chave += n;
    while (d->chave >= 3) {
        unsigned flag = d->cbuf[0]; size_t len = (size_t)d->cbuf[1] << 8 | d->cbuf[2];
        static uint8_t plain[65536];
        if (flag != 0x00 && flag != 0xab) return fail(d, "control frame flag 0x%02x", flag);
        if (!len) return fail(d, "control frame of length 0");
        if (d->chave < 3 + len) break;
        if (d->cstate == CS_ENCRYPTED) {
            if (flag != 0xab) return fail(d, "plaintext control frame after encryption");
            if (len < 16) return fail(d, "encrypted control frame without a full IV");
            if (hc_aes_ctr(d->key, d->cbuf + 3, d->cbuf + 19, len - 16, plain)) return fail(d, "AES-CTR");
            if (encrypted_payload(d, plain, len - 16, now_ms)) return -1;
        } else {
            if (flag == 0xab) return fail(d, "encrypted control frame before the encryption was chosen");
            if (plain_payload(d, d->cbuf + 3, len, now_ms)) return -1;
        }
        memmove(d->cbuf, d->cbuf + 3 + len, d->chave - 3 - len);
        d->chave -= 3 + len;
    }
    return 0;
}

void dm_tick(dm_session *d, long long now_ms)
{
    /* (13.2) ask for the navigation metadata once the phone has sent its device info, again every
     * 5 s until it answers (4 times at most): its data channel may not be up at the first one */
    if (!d->failed && d->cstate == CS_ENCRYPTED && d->c.nav_mask && d->peer_info && !d->nav_answers &&
        d->nav_requests < 4 && now_ms >= d->nav_next_ms) {
        char j[64]; int n = snprintf(j, sizeof j, "{\"RequestAAData\":%d}", d->c.nav_mask);
        if (!dm_send_record(d, 1, 514, (const uint8_t *)j, (size_t)n)) {
            d->nav_requests++;
            note(d, "NAV META request %d sent (module 1 type 514): %s", d->nav_requests, j);
        }
        d->nav_next_ms = now_ms + 5000;
    }
    if (d->failed || d->cstate != CS_ENCRYPTED || d->ka_next < 0 || now_ms < d->ka_next) return;
    if (d->ka_alive) { d->ka_misses = 0; d->ka_alive = 0; }
    else if (++d->ka_misses >= KA_MAX_MISSES) {
        d->ka_next = -1; d->keepalive_timeout = 1;
        note(d, "keep-alive timeout: no GET_PARAMETER from the phone for %d s", KA_MAX_MISSES);
        return;
    }
    d->ka_next = now_ms + KA_INTERVAL;
    if (d->ka_started) { send_request(d, "GET_PARAMETER", NULL); d->our_gets++; }
}
