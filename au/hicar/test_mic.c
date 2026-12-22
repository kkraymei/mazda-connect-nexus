/* SPDX-License-Identifier: AGPL-3.0-or-later
 * (13) mic.c: the AAC encoder, the uplink packet, the RTP clock and the level meter.
 *   test_mic [out.aac [in.raw]]  also writes the encoded test signal and its input
 *   (S16LE 48 kHz stereo) so that a decoder elsewhere can check it (mic_check.py). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mic.h"
#include "hc_crypto.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_clock(void)
{
    /* CarLink's uplink.rs vectors (absolute_timestamp) */
    CHECK(mic_rtp_ts(123000000, 0, 0) == 11070000u);
    CHECK(mic_rtp_ts(123000000, 0, 1024) - mic_rtp_ts(123000000, 0, 0) == 1920u);
    CHECK(mic_rtp_ts(123000000, 2000000, 0) == 11250000u);
    CHECK(mic_rtp_ts(123000000, -2000000, 0) == 10890000u);
    CHECK(mic_rtp_ts(0, -1000000, 0) == 0u - 90000u);
    CHECK(mic_rtp_ts(0, 0, 48000) == 90000u);
}

static void test_packet(void)
{
    uint8_t key[16], iv[16], adts[300], pkt[400], rtp[400];
    size_t i, n;
    for (i = 0; i < 16; i++) { key[i] = (uint8_t)(7 * i + 1); iv[i] = (uint8_t)(0xa0 + i); }
    for (i = 0; i < sizeof adts; i++) adts[i] = (uint8_t)(i * 13);
    n = mic_packet(key, iv, 0x1234, 0xdeadbeef, MIC_SSRC, adts, sizeof adts, pkt, sizeof pkt);
    CHECK(n == 3 + 16 + 12 + sizeof adts);
    CHECK(pkt[0] == 0xab && (size_t)(pkt[1] << 8 | pkt[2]) == n - 3 && !memcmp(pkt + 3, iv, 16));
    CHECK(!hc_aes_ctr(key, pkt + 3, pkt + 19, n - 19, rtp));
    CHECK(rtp[0] == 0x80 && rtp[1] == 96 && rtp[2] == 0x12 && rtp[3] == 0x34);
    CHECK(rtp[4] == 0xde && rtp[5] == 0xad && rtp[6] == 0xbe && rtp[7] == 0xef);
    CHECK(rtp[8] == 0 && rtp[9] == 0 && rtp[10] == 0x04 && rtp[11] == 0x4c);   /* 1100 */
    CHECK(!memcmp(rtp + 12, adts, sizeof adts));
    CHECK(mic_packet(key, iv, 1, 1, 1, adts, sizeof adts, pkt, 100) == 0);       /* does not fit */
}

static void test_meter(void)
{
    int16_t b[480]; size_t i; mic_meter m;
    memset(&m, 0, sizeof m);
    CHECK(mic_meter_rms_db10(&m) == -960 && mic_meter_peak_db10(&m) == -960);
    memset(b, 0, sizeof b); mic_meter_add(&m, b, 480);
    CHECK(mic_meter_rms_db10(&m) == -960);
    memset(&m, 0, sizeof m);
    for (i = 0; i < 480; i++) b[i] = (int16_t)(i & 1 ? -32768 : 32767);
    mic_meter_add(&m, b, 480);
    CHECK(mic_meter_rms_db10(&m) == 0 && mic_meter_peak_db10(&m) == 0);
    memset(&m, 0, sizeof m);
    for (i = 0; i < 480; i++) b[i] = (int16_t)lround(3277.0 * sin(2 * M_PI * 1000 * i / 48000.0));   /* -20 dBFS peak */
    mic_meter_add(&m, b, 480);
    CHECK(mic_meter_peak_db10(&m) == -200);
    CHECK(mic_meter_rms_db10(&m) >= -233 && mic_meter_rms_db10(&m) <= -229);   /* sine: peak - 3 dB */
}

static void test_dc(void)
{
    mic_dc s; long i; int16_t y = 0; double sum2 = 0, in2 = 0;
    memset(&s, 0, sizeof s);
    for (i = 0; i < 48000; i++) y = mic_dc_block(&s, 287);               /* the unit's offset: gone in 1 s */
    CHECK(y == 0);
    memset(&s, 0, sizeof s);
    for (i = 0; i < 48000; i++) {                                         /* 1 kHz kept (< 0.1 dB off) */
        double x = 8000.0 * sin(2 * M_PI * 1000 * i / 48000.0) + 287;
        y = mic_dc_block(&s, (int16_t)lround(x));
        if (i >= 24000) { sum2 += (double)y * y; in2 += (x - 287) * (x - 287); }
    }
    CHECK(fabs(10 * log10(sum2 / in2)) < 0.1);
    memset(&s, 0, sizeof s);
    CHECK(mic_dc_block(&s, 32767) == 32767 && mic_dc_block(&s, -32768) == -32768);   /* clipped, not wrapped */
}

static void test_stereo(void)
{
    int16_t buf[8] = { 1, -2, 3, 4 };
    mic_mono_to_stereo(buf, 4, buf);   /* in place, as the probe does */
    CHECK(buf[0] == 1 && buf[1] == 1 && buf[2] == -2 && buf[3] == -2 && buf[4] == 3 && buf[5] == 3 && buf[6] == 4 && buf[7] == 4);
}

/* 3 s: a 1 kHz tone, a 300 Hz - 3.4 kHz sweep and a 2-tone, mono on both channels at -12 dBFS */
static double signal_at(long i)
{
    double t = i / 48000.0;
    if (t < 1.0) return 0.25 * sin(2 * M_PI * 1000 * t);
    if (t < 2.0) { double u = t - 1.0; return 0.25 * sin(2 * M_PI * (300 * u + 1550 * u * u)); }
    return 0.125 * sin(2 * M_PI * 440 * t) + 0.125 * sin(2 * M_PI * 2500 * t);
}

static void test_encoder(const char *outf, const char *inf)
{
    char err[120]; mic_enc *e = mic_enc_open(64000, err, sizeof err);
    FILE *fo = outf ? fopen(outf, "wb") : NULL, *fi = inf ? fopen(inf, "wb") : NULL;
    int16_t pcm[MIC_FRAME * MIC_CHANNELS]; uint8_t out[2048];
    long frames = 3 * 48000 / MIC_FRAME, f, got = 0, bytes = 0, maxlen = 0, i;
    CHECK(e != NULL);
    if (!e) { fprintf(stderr, "%s\n", err); return; }
    for (f = 0; f < frames + 2; f++) {
        int16_t mono[MIC_FRAME];
        int n;
        for (i = 0; i < MIC_FRAME; i++) mono[i] = (int16_t)lround(32767.0 * (f < frames ? signal_at(f * MIC_FRAME + i) : 0));
        mic_mono_to_stereo(mono, MIC_FRAME, pcm);
        if (fi) fwrite(pcm, sizeof pcm, 1, fi);
        n = mic_enc_frame(e, pcm, out, sizeof out);
        CHECK(n >= 0);
        if (n > 0) {
            CHECK(mic_adts_ok(out, (size_t)n) == (size_t)n);   /* exactly one 48 kHz stereo LC frame */
            if (n > maxlen) maxlen = n;
            got++; bytes += n;
            if (fo) fwrite(out, 1, (size_t)n, fo);
        }
    }
    CHECK(got >= frames);
    CHECK(maxlen <= 1400);   /* one frame per UDP packet */
    printf("encoder: %ld frames in, %ld ADTS frames out, %ld bytes (%.1f kbit/s), largest %ld\n",
           frames + 2, got, bytes, bytes * 8.0 / (got * (double)MIC_FRAME / 48000.0) / 1000.0, maxlen);
    mic_enc_close(e);
    if (fo) fclose(fo);
    if (fi) fclose(fi);
    /* a second encoder in the same process (one per mic session) */
    e = mic_enc_open(64000, err, sizeof err);
    CHECK(e != NULL);
    mic_enc_close(e);
}

/* test_mic --encode in.raw out.aac: S16LE 48 kHz mono in (e.g. a voice recording), the car's
 * AAC out, frame by frame as the probe does it */
static int encode_file(const char *inf, const char *outf)
{
    char err[120]; mic_enc *e = mic_enc_open(64000, err, sizeof err);
    FILE *fi = fopen(inf, "rb"), *fo = fopen(outf, "wb");
    int16_t pcm[MIC_FRAME * MIC_CHANNELS]; uint8_t out[2048]; long frames = 0, bytes = 0; mic_meter m;
    memset(&m, 0, sizeof m);
    if (!e || !fi || !fo) { fprintf(stderr, "encode: %s\n", !e ? err : "cannot open a file"); return 1; }
    for (;;) {
        size_t got = fread(pcm, 2, MIC_FRAME, fi); int n;
        if (!got) break;
        if (got < MIC_FRAME) memset(pcm + got, 0, (MIC_FRAME - got) * 2);
        mic_meter_add(&m, pcm, MIC_FRAME);
        mic_mono_to_stereo(pcm, MIC_FRAME, pcm);
        n = mic_enc_frame(e, pcm, out, sizeof out);
        if (n < 0 || (n > 0 && mic_adts_ok(out, (size_t)n) != (size_t)n)) { fprintf(stderr, "encode: frame %ld failed\n", frames); return 1; }
        fwrite(out, 1, (size_t)n, fo); frames++; bytes += n;
    }
    printf("encoded %ld frames (%.1f s), %ld bytes, input rms %d dB peak %d dB\n", frames, frames * 1024 / 48000.0, bytes,
           mic_meter_rms_db10(&m) / 10, mic_meter_peak_db10(&m) / 10);
    mic_enc_close(e); fclose(fi); fclose(fo);
    return 0;
}

int main(int argc, char **argv)
{
    uint8_t bad[8] = { 0xff, 0xf1, 0x50, 0x80, 0, 0, 0, 0 };   /* 44.1 kHz header */
    if (argc == 4 && !strcmp(argv[1], "--encode")) return encode_file(argv[2], argv[3]);
    test_clock();
    test_packet();
    test_meter();
    test_stereo();
    test_dc();
    CHECK(mic_adts_ok(bad, sizeof bad) == 0);
    test_encoder(argc > 1 ? argv[1] : NULL, argc > 2 ? argv[2] : NULL);
    printf("test_mic: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
