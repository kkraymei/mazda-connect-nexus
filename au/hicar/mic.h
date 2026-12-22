/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * (13) The car's microphone for the phone: AAC encoding and the uplink packets. Pure logic.
 *
 * What HiCar asks for (service mic1, ServiceType 2; the shape CarLink's HiCar code uses):
 *   AAC-LC, 48 kHz, 2 channels, one ADTS frame (1024 samples) per RTP packet:
 *     RTP  80 60 BE16(seq) BE32(ts) BE32(SSRC = 1100) | ADTS frame   (no 12-byte bus header:
 *          the phone's own non-bus streams, e.g. SSRC 0x103eb in run 030, carry plain ADTS too)
 *     ts   90 kHz on the phone's clock: (capture start + phone offset) * 90000 / 1e6
 *          + samples * 90000 / 48000
 *   the packet on UDP: AB BE16(16 + n) IV16 AES-128-CTR(RTP), keyed with the HiChain session
 *   key, the same framing as the phone's audio to us.
 * The encoder is VisualOn's vo-aacenc (aacenc/, Apache-2.0), C only.
 */
#ifndef HICAR_MIC_H
#define HICAR_MIC_H
#include <stddef.h>
#include <stdint.h>

#define MIC_RATE 48000
#define MIC_CHANNELS 2
#define MIC_FRAME 1024            /* samples per channel in one AAC frame */
#define MIC_SSRC 1100u
#define MIC_RTP_RATE 90000

typedef struct mic_enc mic_enc;
/* NULL on failure (err says why) */
mic_enc *mic_enc_open(int bitrate, char *err, size_t errn);
/* one frame: MIC_FRAME * MIC_CHANNELS interleaved samples in, one ADTS frame out.
 * The length, 0 when the encoder gave nothing yet, -1 on an error. */
int mic_enc_frame(mic_enc *e, const int16_t *pcm, uint8_t *out, size_t cap);
void mic_enc_close(mic_enc *e);

/* ADTS header check: the frame length, or 0 if p does not start a 48 kHz stereo AAC-LC frame
 * that fits in n bytes */
size_t mic_adts_ok(const uint8_t *p, size_t n);

/* the RTP timestamp for the frame starting at `samples` (48 kHz) of a capture that started at
 * origin_us on our clock, the phone's clock being ours + offset_us */
uint32_t mic_rtp_ts(long long origin_us, long long offset_us, unsigned long long samples);

/* AB BE16 IV16 AES-CTR(RTP header + ADTS); the packet length, 0 if it does not fit */
size_t mic_packet(const uint8_t key[16], const uint8_t iv[16], uint16_t seq, uint32_t ts, uint32_t ssrc,
                  const uint8_t *adts, size_t n, uint8_t *out, size_t cap);

/* (13.2.1) DC blocker, y = x - x[-1] + 0.995 y[-1] (corner about 40 Hz at 48 kHz): the unit's mic
 * input sits about +287 off zero (runs 034-039) */
typedef struct { int32_t x1, y1; } mic_dc;
int16_t mic_dc_block(mic_dc *s, int16_t x);

/* mono capture -> the stereo frame the encoder takes (the same signal on both channels) */
void mic_mono_to_stereo(const int16_t *mono, size_t frames, int16_t *stereo);

/* levels over a block, in tenths of a dB below full scale (0 = full scale, -960 = silence) */
typedef struct { long long n; double sum2; int peak; } mic_meter;
void mic_meter_add(mic_meter *m, const int16_t *p, size_t n);
int mic_meter_rms_db10(const mic_meter *m);
int mic_meter_peak_db10(const mic_meter *m);
#endif
