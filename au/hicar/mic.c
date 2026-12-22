/* SPDX-License-Identifier: AGPL-3.0-or-later
 * (13) The car's microphone for the phone: see mic.h. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mic.h"
#include "hc_crypto.h"
#include "voAAC.h"
#include "cmnMemory.h"

struct mic_enc {
    VO_AUDIO_CODECAPI api;
    VO_HANDLE h;
    VO_MEM_OPERATOR mem;
};

mic_enc *mic_enc_open(int bitrate, char *err, size_t errn)
{
    mic_enc *e = calloc(1, sizeof *e);
    VO_CODEC_INIT_USERDATA ud;
    AACENC_PARAM p;
    VO_U32 r;
    if (!e) { snprintf(err, errn, "out of memory"); return NULL; }
    voGetAACEncAPI(&e->api);
    e->mem.Alloc = cmnMemAlloc; e->mem.Copy = cmnMemCopy; e->mem.Free = cmnMemFree;
    e->mem.Set = cmnMemSet; e->mem.Check = cmnMemCheck;
    memset(&ud, 0, sizeof ud);
    ud.memflag = VO_IMF_USERMEMOPERATOR; ud.memData = &e->mem;
    if ((r = e->api.Init(&e->h, VO_AUDIO_CodingAAC, &ud)) != VO_ERR_NONE || !e->h) {
        snprintf(err, errn, "AAC encoder Init 0x%08x", (unsigned)r); free(e); return NULL;
    }
    memset(&p, 0, sizeof p);
    p.sampleRate = MIC_RATE; p.bitRate = bitrate; p.nChannels = MIC_CHANNELS; p.adtsUsed = 1;
    if ((r = e->api.SetParam(e->h, VO_PID_AAC_ENCPARAM, &p)) != VO_ERR_NONE) {
        snprintf(err, errn, "AAC encoder SetParam (%d bit/s) 0x%08x", bitrate, (unsigned)r);
        e->api.Uninit(e->h); free(e); return NULL;
    }
    return e;
}

int mic_enc_frame(mic_enc *e, const int16_t *pcm, uint8_t *out, size_t cap)
{
    VO_CODECBUFFER in, o; VO_AUDIO_OUTPUTINFO info; VO_U32 r;
    memset(&in, 0, sizeof in); memset(&o, 0, sizeof o); memset(&info, 0, sizeof info);
    in.Buffer = (VO_PBYTE)pcm; in.Length = MIC_FRAME * MIC_CHANNELS * 2;
    if (e->api.SetInputData(e->h, &in) != VO_ERR_NONE) return -1;
    o.Buffer = out; o.Length = (VO_U32)cap;
    r = e->api.GetOutputData(e->h, &o, &info);
    if (r == VO_ERR_INPUT_BUFFER_SMALL) return 0;
    if (r != VO_ERR_NONE || o.Length > cap) return -1;
    return (int)o.Length;
}

void mic_enc_close(mic_enc *e)
{
    if (!e) return;
    e->api.Uninit(e->h);
    free(e);
}

size_t mic_adts_ok(const uint8_t *p, size_t n)
{
    size_t len;
    if (n < 7 || p[0] != 0xff || (p[1] & 0xf6) != 0xf0) return 0;
    if ((p[2] >> 6) != 1) return 0;                    /* profile: AAC LC */
    if (((p[2] >> 2) & 15) != 3) return 0;             /* sampling index 3 = 48 kHz */
    if (((p[2] & 1) << 2 | p[3] >> 6) != 2) return 0;  /* 2 channels */
    len = (size_t)(p[3] & 3) << 11 | (size_t)p[4] << 3 | p[5] >> 5;
    if (len < 7 || len > n) return 0;
    return len;
}

uint32_t mic_rtp_ts(long long origin_us, long long offset_us, unsigned long long samples)
{
    long long us = origin_us + offset_us, t;
    /* floor division, so that a negative phone time wraps like the 32-bit field does */
    t = us >= 0 ? us * 9 / 100 : -((-us * 9 + 99) / 100);
    return (uint32_t)t + (uint32_t)(samples * MIC_RTP_RATE / MIC_RATE);
}

size_t mic_packet(const uint8_t key[16], const uint8_t iv[16], uint16_t seq, uint32_t ts, uint32_t ssrc,
                  const uint8_t *adts, size_t n, uint8_t *out, size_t cap)
{
    uint8_t rtp[12 + 8192];
    size_t rn = 12 + n, total = 3 + 16 + rn;
    if (n > sizeof rtp - 12 || total > cap || 16 + rn > 0xffff) return 0;
    rtp[0] = 0x80; rtp[1] = 96;
    rtp[2] = (uint8_t)(seq >> 8); rtp[3] = (uint8_t)seq;
    rtp[4] = (uint8_t)(ts >> 24); rtp[5] = (uint8_t)(ts >> 16); rtp[6] = (uint8_t)(ts >> 8); rtp[7] = (uint8_t)ts;
    rtp[8] = (uint8_t)(ssrc >> 24); rtp[9] = (uint8_t)(ssrc >> 16); rtp[10] = (uint8_t)(ssrc >> 8); rtp[11] = (uint8_t)ssrc;
    memcpy(rtp + 12, adts, n);
    out[0] = 0xab; out[1] = (uint8_t)((16 + rn) >> 8); out[2] = (uint8_t)(16 + rn);
    memcpy(out + 3, iv, 16);
    if (hc_aes_ctr(key, iv, rtp, rn, out + 19)) return 0;
    return total;
}

int16_t mic_dc_block(mic_dc *s, int16_t x)
{
    /* y in Q8 so that the slow decay keeps its precision; 0.995 = 32604 / 32768 */
    int32_t y = (int32_t)((int64_t)(x - s->x1) * 256 + ((int64_t)s->y1 * 32604) / 32768);
    int32_t out = y >= 0 ? (y + 128) >> 8 : -((-y + 128) >> 8);
    s->x1 = x; s->y1 = y;
    return (int16_t)(out > 32767 ? 32767 : out < -32768 ? -32768 : out);
}

void mic_mono_to_stereo(const int16_t *mono, size_t frames, int16_t *stereo)
{
    size_t i;
    for (i = frames; i-- > 0;) { stereo[2 * i] = stereo[2 * i + 1] = mono[i]; }
}

void mic_meter_add(mic_meter *m, const int16_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        int v = p[i] < 0 ? -(int)p[i] : p[i];
        m->sum2 += (double)p[i] * p[i];
        if (v > m->peak) m->peak = v;
    }
    m->n += (long long)n;
}

static int db10(double ratio) { return ratio <= 1e-48 ? -960 : (int)lround(200.0 * log10(ratio)); }   /* 20 log10, in tenths */

int mic_meter_rms_db10(const mic_meter *m)
{
    if (!m->n) return -960;
    { int d = db10(sqrt(m->sum2 / (double)m->n) / 32768.0); return d < -960 ? -960 : d; }
}

int mic_meter_peak_db10(const mic_meter *m)
{
    int d = db10((double)m->peak / 32768.0);
    return d < -960 ? -960 : d;
}
