/* SPDX-License-Identifier: AGPL-3.0-or-later
 * HiSight (HiCar screen projection), car side: the control connection (RTSP-style text in
 * BE32-length frames, plaintext until the phone's ANNOUNCE is answered, then AES-128-CTR with the
 * HiChain session key, IV16 || ciphertext per frame), capability negotiation, SETUP / PLAY, and the
 * video connection (BE32 length || RTP packet, RTP payloads joined into PES by the marker bit, the
 * PES header in plaintext and the H.264 elementary stream after it as IV16 || AES-CTR).
 *
 * Written from the protocol as GGBondLab/OpenHC core:hisight implements it (GPL-3.0, commit
 * 5acc74f7); vectors/hisight-vectors.json is that project's reference output and test_hisight.c
 * replays it. All three connections are opened by the car to the phone. No input (touch / keys)
 * encoding: the CMU's touch panel is out of order (DTC B108E).
 */
#ifndef HISIGHT_H
#define HISIGHT_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* ---- control messages (exposed for the tests) ---------------------------------------- */
#define HS_MAX_HEADERS 24

typedef struct {
    char first[256];
    int nh;
    char name[HS_MAX_HEADERS][32];
    char value[HS_MAX_HEADERS][512];
    const uint8_t *body;      /* points into the parsed payload */
    size_t body_len;
    long cseq;
} hs_msg;

/* Parse one decrypted control payload. 0 = ok, -1 = malformed (err says why). */
int hs_parse(const uint8_t *p, size_t n, hs_msg *m, char *err, size_t errcap);
const char *hs_header(const hs_msg *m, const char *lname);
/* Method of a request line ("GET_PARAMETER * RTSP/1.0" -> "GET_PARAMETER"); -1 if invalid. */
int hs_request_method(const char *line, char *method, size_t cap);
/* The Date header text: "yyyy-MM-dd HH:mm:ss AM|PM Www" in local time. */
void hs_date(time_t t, char out[40]);
/* Transport of the SETUP answer: video and remote-control ports (-1 = none); -1 if invalid. */
int hs_parse_transport(const char *v, int *server, int *remote);

/* ---- configuration and session ------------------------------------------------------- */
typedef struct {
    int screen_w, screen_h, video_w, video_h, fps, dpi;
    int gop, bitrate;            /* 0: not declared */
    int touch, keys, text;       /* declared input capabilities (probe 11: keys, for the knob) */
    int device_type;             /* 4 (car) */
} hs_config;

enum { HS_CH_CONTROL = 0, HS_CH_VIDEO = 1, HS_CH_REMOTE = 2 };
enum { HS_END_NONE = 0, HS_END_CONTROL_CLOSED, HS_END_VIDEO_CLOSED, HS_END_REMOTE_CLOSED,
       HS_END_LOCAL_SHUTDOWN, HS_END_PEER_TEARDOWN };

typedef struct {
    void (*send)(void *ctx, int ch, const uint8_t *p, size_t n);
    void (*connect)(void *ctx, int ch, int port);
    void (*negotiated)(void *ctx, int w, int h, int fps);
    void (*play_accepted)(void *ctx);
    void (*ended)(void *ctx, int reason);
    void (*note)(void *ctx, const char *text);
    void *ctx;
} hs_io;

typedef int (*hs_random)(void *ctx, uint8_t *out, size_t n);

typedef struct hs_out hs_out;   /* queued outputs (internal) */

typedef struct {
    hs_config cfg;
    uint8_t key[16];
    hs_random rnd; void *rctx;
    hs_io io;
    /* control */
    uint8_t *buf; size_t have, cap;
    struct { long cseq; int kind; } pending[16];
    int npending;
    long last_cseq;
    int started, crypto_ready, options_received, options_skip_noted, content_type_noted;
    int sel_set, sel_w, sel_h, sel_fps;
    int setup_set, video_port, remote_port;
    int video_connected, remote_connected, play_requested, control_eof, failed, ended;
    int end_reason;
    hs_out *queue, *carry;           /* outputs of the current feed / held back after an error */
    char err[200];
    /* stats for the log */
    int gets, keepalives, sets, triggers;
} hs_session;

int  hs_init(hs_session *s, const hs_config *c, const uint8_t key[16], hs_random rnd, void *rctx, const hs_io *io);
/* The control connection is up: sends the plaintext ANNOUNCE. */
int  hs_start(hs_session *s);
/* Bytes from the control connection; now = wall clock (Date headers). -1 = protocol error (s->err),
 * call hs_shutdown() afterwards. */
int  hs_feed_control(hs_session *s, const uint8_t *p, size_t n, time_t now);
int  hs_control_closed(hs_session *s);
int  hs_video_connected(hs_session *s);
int  hs_remote_connected(hs_session *s);
void hs_video_closed(hs_session *s);
void hs_remote_closed(hs_session *s);
void hs_shutdown(hs_session *s);
void hs_free(hs_session *s);

/* Capabilities (exposed for the tests): GET_PARAMETER answer body for a query body;
 * -1 when the query is malformed. */
int hs_caps_response(const hs_config *c, const uint8_t *q, size_t n, char *out, size_t cap);
/* SET_PARAMETER selection: 0 ok (sets w, h, fps when the body selects a video format, *has = 1),
 * -1 parse error, -2 rejected, 1 the body is a trigger. */
int hs_caps_select(const hs_config *c, const uint8_t *body, size_t n, int *has, int *w, int *h, int *fps,
                   void (*note)(void *, const char *), void *ctx);

/* ---- input (probe 11) ------------------------------------------------------------------
 * One key event for the input connection (the phone's remotectl_port, opened by the car; no
 * handshake, nothing comes back): 00 | category 0 (GENERIC) | BE16 total length (38) | IV16 ||
 * AES-128-CTR(FF x6 || action (3 down, 4 up) | BE16 9 | 0 | BE16 Android keycode | 00 00 | BE32 meta).
 * As OpenHC core:hisight UibcEncoder writes it (vectors/hisight-vectors.json "remote").
 * Returns the packet length (38), or -1 for a code above 65535. */
#define HS_KEY_PACKET 38
int hs_uibc_key(const uint8_t key[16], const uint8_t iv[16], int down, int code, uint32_t meta,
                uint8_t out[HS_KEY_PACKET]);

/* ---- video ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *es; size_t len;    /* Annex-B H.264 access unit, valid during the callback */
    uint32_t rtp_ts; uint32_t pts90k;
    int first_seq, last_seq;
    int gap;                          /* sequence jumps since the previous frame (frames were lost) */
} hs_frame;

typedef struct {
    uint8_t key[16];
    void (*frame)(void *ctx, const hs_frame *f);
    void *ctx;
    int state;
    uint8_t head[12]; int head_fill;
    uint32_t packet_len, header_len, skip, payload_left;
    int csrc, ext, marker, seq; uint32_t ts, ssrc;
    int last_seq; int have_ssrc; uint32_t stream_ssrc, pes_ts; int pes_first_seq, pes_packets;
    int resync, gap_jumps;
    uint8_t *pes; size_t pes_len, pes_cap;
    uint8_t *es; size_t es_cap;
    int failed; char err[120];
    long long frames, packets, bytes, gaps, lost, discarded;
} hs_video;

void hs_video_init(hs_video *v, const uint8_t key[16], void (*frame)(void *, const hs_frame *), void *ctx);
int  hs_video_feed(hs_video *v, const uint8_t *p, size_t n);   /* -1: stream broken (v->err) */
int  hs_video_finish(hs_video *v);                              /* -1: half a packet / PES left */
void hs_video_free(hs_video *v);
/* NAL unit types in an access unit (start codes 00 00 01 / 00 00 00 01); returns how many. */
int  hs_nal_types(const uint8_t *p, size_t n, int *types, int max);

#endif
