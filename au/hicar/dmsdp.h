/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * DMSDP device session, car side (probe 9): the layer after HiChain
 * authentication and before screen projection. Pure logic, no I/O.
 *
 *   business-20 TCP ("session"): 7F EA(module) EA(length) payload CRC16/ARC(LE).
 *     The phone sends one 16-byte negotiation (module 1, first byte 0); the car
 *     answers result 0 || BE16(control port) || 13 zero bytes.
 *   control TCP (the port named above): flag(1) BE16(length) payload; flag 00 =
 *     plaintext, AB = IV(16) || AES-128-CTR ciphertext, keyed with the 16-byte
 *     HiChain session key. The car opens with a plaintext
 *       OPTIONS * DMSDP/1.0  CryptoVer 1, CryptoAbility 222, CryptoAlg aes128-ctr, ...
 *     the phone selects encryption with a plaintext SET_PARAMETER (CryptoSwitch),
 *     the car answers 200 in plaintext and everything after is encrypted:
 *       GET_PARAMETER (keep-alive, both ways, every second, 10 misses = dead),
 *       SET_PARAMETER TimeServerPort/TimeUsHigh/TimeUsLow (time sync, answer 200),
 *       '$' BE32(module) BE32(type) BE16(n) data   device records:
 *         module 3 type -1: EA(command) body; 101 device info (JSON, answered once
 *         with ours), 102 service info, 103 service status, 104 service request
 *         (BE32 mask; answered with our 102 per matching service), 105 disconnect
 *         type; module 5 type -1: EA(101) EA(port) = the phone's HiSight port.
 *   (10.1) speaker: with c.speaker the car also declares service type 4 "speaker1" (102,
 *     property 2102 = AAC, two audio buses). When the phone wants to play it sends
 *     SET_PARAMETER ServiceID speaker1, DataSessionID, Simple 1, body msdp_trigger_method:
 *     OPTIONS; the car answers 200 and sends SETUP (Transport client_port=P--1, UDP for
 *     HiCar 14 and older, TCP after) and the phone sends its audio to port P. Focus messages
 *     arrive as module 4 records. Only logged here (no playback).
 *   (13) microphone: with c.mic the device info says "5002": true and the car answers the
 *     phone's service request bit 2 with service type 2 "mic1" (48 kHz). When the phone wants to
 *     listen it sends SET_PARAMETER ServiceID mic1, ServiceType 2, trigger OPTIONS; the car
 *     answers 200 and sends OPTIONS (Simple 0, the crypto offer); the phone selects the crypto
 *     (SET_PARAMETER CryptoSwitch, answered 200 + CryptoVer 1), names the format (AudioParameter,
 *     200), sends SETUP with its client_port (200 + server_port) and PLAY (200): from then on
 *     the car sends to that UDP port (mic.h). TEARDOWN / trigger TEARDOWN / CLOSE end it.
 *     The flow is the one CarLink's HiCar code (Aki894/CarLink, dmsdp.rs) implements.
 *
 * Wire facts from GGBondLab/OpenHC core:dmsdp (wired path); written from those
 * facts and checked against its cross vectors (test_dmsdp.c).
 */
#ifndef HICAR_DMSDP_H
#define HICAR_DMSDP_H
#include <stddef.h>
#include <stdint.h>
#include "hichain.h"   /* hc_rand_fn */

enum { DM_CH_SESSION = 0, DM_CH_CONTROL = 1 };

typedef struct {
    char self_id[65];        /* the car's deviceId (64 hex) */
    char name[64];           /* deviceName / btName shown on the phone */
    char bt[18];             /* XX:XX:XX:XX:XX:XX */
    char local_ip[16], phone_ip[16];
    char model[9];           /* 8 hex: property 2003 */
    int display;             /* declare the display service (type 8) */
    int width, height, video_w, video_h, dpi, fps, codec, gop, bitrate;   /* gop/bitrate 0 = omitted */
    char density[16];        /* written as is, e.g. "1.0" */
    int udp_ka;              /* OPTIONS UdpKA (we only do TCP keep-alive: 0) */
    int ka_retry, platform;
    int speaker;             /* (10.1) declare the speaker service (type 4) */
    unsigned audio_port;     /* port P named in the audio SETUP */
    int audio_udp;           /* 1: SETUP without "TCP: 1" (the phone sends UDP) */
    int audio_pcm;           /* (12.1) 1: SETUP "Codec: 0" (PCM, as the phone's own ParaAudio says); 0: "Codec: 1" (AAC, OpenHC) */
    int mic;                 /* (13) declare the microphone (service type 2 "mic1") */
    int nav_mask;            /* (13.2) RequestAAData sent on module 1 type 514 (4 = navigation); 0 = not asked */
    int modem;               /* (14.5) phone calls over HiCar: declare modemMic (256) / modemSpeaker (512), answer
                              * the virtualModem capability query (module 1 type 523) with errorCode 100000 */
} dm_config;

typedef struct {
    void (*send)(void *ctx, int channel, const uint8_t *p, size_t n);
    void (*note)(void *ctx, const char *text);
    void *ctx;
    /* (12.2) optional: 1 = the phone asked for an audio data session (called before the SETUP goes
     * out, so c.audio_pcm may still be changed), 2 = it ended one (TEARDOWN / CLOSE) */
    void (*audio)(void *ctx, int event);
    /* (13) optional: 1 = the phone listens now (PLAY): send to its UDP port; 2 = it stopped */
    void (*mic)(void *ctx, int event, unsigned port);
    /* (13.2) optional: one navigation metadata record (module 1 type 527, JSON) */
    void (*nav)(void *ctx, const uint8_t *p, size_t n);
} dm_io;

typedef struct {
    dm_config c; uint8_t key[16]; hc_rand_fn rnd; void *rctx; dm_io io;
    unsigned control_port;
    uint8_t sbuf[1024]; size_t shave;
    uint8_t cbuf[70000]; size_t chave;
    int cstate, cseq;
    long long ka_next; int ka_alive, ka_misses, ka_started;
    int local_info_sent, display_announced;
    char peer_id[257];
    /* what happened (read by the caller) */
    int negotiations, encrypted, peer_udp_ka, keepalive_timeout, peer_info, time_syncs, peer_gets, our_gets;
    int services_requested, display_port, unrecognized, failed;
    /* (10.1) audio */
    int speaker_announced, audio_triggers, audio_setups, audio_setup_ok, audio_teardowns, audio_focus, audio_setup_cseq;
    /* (12.6) the phone's state, module 1 records 504 {"callState":N} (0 idle, 1 ringing, 2 in a call)
     * and 505 {"voiceState":N} (0 idle, else the assistant is listening / talking) */
    int call_state, voice_state, state_records;
    /* (14.2) 103 action 202 on display1 from the phone: the car icon in HiCar (back to the car) */
    int return_to_car;
    char audio_session[24], audio_para[160];
    /* (13) the microphone's data session */
    int mic_announced, mic_triggers, mic_crypto, mic_setups, mic_plays, mic_stops, mic_on, mic_phase;
    unsigned mic_port;
    char mic_session[24], mic_para[160];
    /* the phone's clock from its time sync (TimeUsHigh / TimeUsLow) and our now_ms then */
    long long peer_time_us, peer_time_at_ms; int peer_time_set;
    /* (13.2) navigation metadata: requests sent, answers, granted (-1 not named), 527 records */
    int nav_requests, nav_answers, nav_granted, nav_records; long long nav_next_ms;
    int nav_port, nav_stopped; /* type 17 cmdId 5 and type 503 focus */
    /* (14.5) calls: virtualModem queries answered, modem services announced, modem data sessions seen */
    int modem_queries, modem_mic_announced, modem_speaker_announced, modem_speaker_triggers, modem_mic_triggers;
    char mic_name[16];   /* the microphone service of the current data session: mic1 or modemMic */
    unsigned long services_mask;
    char peer_name[128], fail[200];
} dm_session;

int dm_init(dm_session *d, const dm_config *c, const uint8_t key[16], unsigned control_port,
            hc_rand_fn rnd, void *rctx, const dm_io *io);
/* bytes from the business-20 connection; -1 = malformed (d->failed, d->fail) */
int dm_session_feed(dm_session *d, const uint8_t *p, size_t n);
/* the phone connected to the control port: sends OPTIONS */
void dm_control_connected(dm_session *d, long long now_ms);
int dm_control_feed(dm_session *d, const uint8_t *p, size_t n, long long now_ms);
void dm_control_closed(dm_session *d);
void dm_tick(dm_session *d, long long now_ms);
/* encrypted device record from the car (tests; module/type as on the wire) */
int dm_send_record(dm_session *d, uint32_t module, int32_t type, const uint8_t *data, size_t n);
void dm_display_status(dm_session *d, int action);   /* 14.2 */
void dm_wipe(dm_session *d);
#endif
