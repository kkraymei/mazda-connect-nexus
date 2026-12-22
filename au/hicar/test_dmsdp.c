/* SPDX-License-Identifier: AGPL-3.0-or-later
 * dmsdp.c against the DMSDP cross vectors in GGBondLab/OpenHC (core/dmsdp
 * CrossVectors.kt, GPL-3.0): an independent implementation produced them from
 * synthetic values (session key 00..0f, IV bytes (i * 37 + 11) mod 256, device
 * id "0123456789ABCDEF" x 4, model ABCDEF01, bt 0A:1B:2C:3D:4E:5F, 192.0.2.x).
 * The whole TCP keep-alive session must come out byte for byte the same. */
#include "dmsdp.h"
#include "hc_crypto.h"
#include "nearby.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define SESSION_NEG_REQUEST "7f81900000000000000000000000000000000019e7"
#define TCP_SESSION_REPLY "7f8190009c4100000000000000000000000000c4cf"
#define CTR_IV_ZERO "0000000000000000000000000000000089d15e59cfcc7bf11621f50ac4bcb11a53025ec6d19094682c18c98c17d41e3d6994a672b8"
#define CTR_IV_LOW64_CARRY "0000000000000000ffffffffffffffff39a7ef0a0a5852a8bfd2032344bf9412c6a13b37878f5b826f4f8162a1c8d8797346139595c0b41e497bbde365f42d0a"
#define CTR_IV_FULL_WRAP "ffffffffffffffffffffffffffffffff3c441f32ce07822364d7a2990e50bb1325d4e948bd5e1296afc0bf87095a724826f577083a172c86663a550c15a73a4e"
#define PHONE_101 "e57b226465766963654964223a2022464544434241393837363534333231304645444342413938373635343332313046" \
    "45444342413938373635343332313046454443424139383736353433323130222c202264657669636554797065223a20" \
    "312c20226465766963654e616d65223a2022e59088e68890e6898be69cba222c20226c6f63616c4970223a2022313932" \
    "2e302e322e3230222c202270726f70657274696573223a207b2235303031223a20747275657d7d"
#define DEVICE_101_REPLY_DISPLAY "e57b226465766963654964223a2230313233343536373839414243444546303132333435363738394142434445463031" \
    "323334353637383941424344454630313233343536373839414243444546222c226465766963654e616d65223a22e6b5" \
    "8be8af95e8bda6e69cba20c39c6ec3af222c2264657669636554797065223a342c22626c7565746f6f74684d6163223a" \
    "2230413a31423a32433a33443a34453a3546222c2262744e616d65223a22e6b58be8af95e8bda6e69cba20c39c6ec3af" \
    "222c226c6f63616c4970223a223139322e302e322e3130222c2272656d6f74654970223a223139322e302e322e323022" \
    "2c22706f7274223a2d312c22627573696e6573734964223a312c2270726f70657274696573223a7b2231303035223a31" \
    "3238302c2231303036223a3438302c2231303132223a313932302c2231303133223a3732302c2231303131223a323430" \
    "2c2231303135223a33302c2231303134223a312c2231303136223a36302c2231303137223a383030303030302c223230" \
    "3033223a224142434445463031227d7d"
#define DEVICE_101_REPLY_PLAIN "e57b226465766963654964223a2230313233343536373839414243444546303132333435363738394142434445463031" \
    "323334353637383941424344454630313233343536373839414243444546222c226465766963654e616d65223a224f70" \
    "656e4843222c2264657669636554797065223a342c22626c7565746f6f74684d6163223a2230413a31423a32433a3344" \
    "3a34453a3546222c2262744e616d65223a224f70656e4843222c226c6f63616c4970223a223139322e302e322e313022" \
    "2c2272656d6f74654970223a223139322e302e322e3230222c22706f7274223a2d312c22627573696e6573734964223a" \
    "312c2270726f70657274696573223a7b2232303033223a224142434445463031227d7d"
#define DEVICE_101_REPLY_MIN "e57b226465766963654964223a2230313233343536373839414243444546303132333435363738394142434445463031" \
    "323334353637383941424344454630313233343536373839414243444546222c226465766963654e616d65223a224f70" \
    "656e4843222c2264657669636554797065223a342c22626c7565746f6f74684d6163223a2230413a31423a32433a3344" \
    "3a34453a3546222c2262744e616d65223a224f70656e4843222c226c6f63616c4970223a223139322e302e322e313022" \
    "2c2272656d6f74654970223a223139322e302e322e3230222c22706f7274223a2d312c22627573696e6573734964223a" \
    "312c2270726f70657274696573223a7b2231303035223a3830302c2231303036223a3438302c2231303132223a383030" \
    "2c2231303133223a3438302c2231303131223a3136302c2231303135223a36302c2231303134223a312c223230303322" \
    "3a224142434445463031227d7d"
#define DEVICE_102_DISPLAY_MIN "e67b226465766963654964223a2230313233343536373839414243444546303132333435363738394142434445463031" \
    "323334353637383941424344454630313233343536373839414243444546222c226465766963654e616d65223a224f70" \
    "656e4843222c227365727669636554797065223a382c22736572766963654964223a22646973706c617931222c227072" \
    "6f70657274696573223a7b2234303031223a312e302c2231303039223a3830302c2231303130223a3438307d2c227374" \
    "61747573223a7b7d7d"
#define TCP_OPTIONS "00007e4f5054494f4e53202a20444d5344502f312e300d0a43727970746f5665723a20310d0a43727970746f4162696c" \
    "6974793a203232320d0a43727970746f416c673a206165733132382d6374720d0a5564704b413a20310d0a4b61526574" \
    "72793a203136300d0a4c6f7744656c61793a20310d0a435365713a20310d0a0d0a"
#define TCP_CRYPTO_200 "000062444d5344502f312e3020323030204f4b0d0a435365713a20310d0a43727970746f5665723a20310d0a43727970" \
    "746f5377697463683a203232320d0a43727970746f416c673a206165733132382d6374720d0a506c6174666f726d3a20" \
    "300d0a0d0a"
#define TCP_TIME_200 "ab002f0b30557a9fc4e90e33587da2c7ec1136624c2dcba8136a13c9b3f4bd9fd01048a215d08365f5724e8acb9b7532ad63"
#define TCP_DEVICE_101 "ab01ab5b80a5caef14395e83a8cdf2173c61865d28180b789e73c5b90813fd79e9ce7602e396a68e98c4d0fab074a99e" \
    "81d0fb4558b30797b8c32bf772bc658f4189d64f958c38f0ea88125299858dbac9a76cfeed97b5fa2c61ef49b5438a68" \
    "da43ab77d65119ce2991a5ac9cc1d36d6a0053f45b2588b1ceeac9263c998f49d02500c129225be2c76c385de8f9fecc" \
    "273a945e880d4ec686ad665024caf5b448bab472a1d7609e69b3f171c4ffea0d87af66e25c256a6feb6c481cca0eebcb" \
    "32de3530871e3a90b20bc03d3bda408b56be55b4015f6c47fd10bdf513eeaa6484a9a120961bb192e6ee3084f1ff4ff9" \
    "513909b541c7d875b2c19194772bc11ffc631c638ac187b69b4bea6b51f87f5886d642badca84031abd9fc8348b0bb37" \
    "59634bb7a0553e23ddbde9032b53d8223b885a554a59f3b8d34bb80719e822de79e2cc437ffdb706f21a48d5207c28bf" \
    "60467662d350262eb56048b281f024c931a3b4d25a3e1af70e3168cf16651a2d0548234bb731f5d302b366ded8509a51" \
    "cfb61b3c35a98de22b70ad9abecc052e5e6244079d4703f460a930c72c1b46c0d789a5f5d46787af875e49565754"
#define TCP_DEVICE_102 "ab00f1abd0f51a3f6489aed3f81d42678cb1d6100d62401f11fbb9625f14f75d2d864cdbeff8657c89092c7c07e87b2c" \
    "7b94d233a8213f397cae3843794cbfd787b594907d4a02c7b1e08a9434f06c654e4a9f3bc1dc225c8b88640e86c9356f" \
    "a413f9903078ed8398c59e4f77de1a639878f5191e91434afe3b925e5e8476500f06b4a4053924f92f4a0dd4dc3e38b4" \
    "6d26f1af9beb007d766171549568222f7104bc30409e2da8b284824d522370dedfc5240e75503adcfc42db59d53c7e21" \
    "2868e94a6bc61df8d1741b591fb1b609a621996669f3389e87e08cd42d91dce043aaf885c269dceefd67e46a3e77dffd" \
    "8f52f32c"
#define TCP_MANAGEMENT_9 "ab0028fb20456a8fb4d9fe23486d92b7dc0126faca3d1ffd4f14f99eb398ee0dca948216ce41b46ce0fe90"
#define TCP_KEEPALIVE_GET_2 "ab00364b7095badf04294e7398bde2072c51760f825cf716c5a52d9ae42c56ca0c652d0dacacdb2231ee58fe6f220a8be72351d84d23d0a8d3"
#define TCP_KEEPALIVE_GET_3 "ab00369bc0e50a2f54799ec3e80d32577ca1c61a2258c013b48a2316b1284730e2b1e029fa014e6dce53a410d95143802e5692e5a66b00dfbc"

static const uint8_t KEY[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

static size_t unhex(const char *s, uint8_t *o) { size_t n = 0; while (s[0] && s[1]) { unsigned x; sscanf(s, "%2x", &x); o[n++] = (uint8_t)x; s += 2; } return n; }
static void hex(const uint8_t *p, size_t n, char *o) { size_t i; for (i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", p[i]); o[2 * n] = 0; }

/* IV bytes: (i * 37 + 11) mod 256 over the whole run */
static int seq_index;
static int seq_rand(void *ctx, uint8_t *out, size_t n) { size_t k; (void)ctx; for (k = 0; k < n; k++) out[k] = (uint8_t)((seq_index + (int)k) * 37 + 11); seq_index += (int)n; return 0; }

/* what the session sent */
static uint8_t sent[8][4096]; static size_t sentn[8]; static int sentch[8], nsent;
static void cap_send(void *ctx, int ch, const uint8_t *p, size_t n) { (void)ctx; if (nsent < 8 && n <= sizeof sent[0]) { memcpy(sent[nsent], p, n); sentn[nsent] = n; sentch[nsent] = ch; nsent++; } }
static void cap_note(void *ctx, const char *t) { (void)ctx; if (getenv("DM_TEST_NOTES")) printf("    note: %s\n", t); }
static int sent_is(int i, int ch, const char *want)
{
    static char h[8200];
    if (i >= nsent || sentch[i] != ch) return 0;
    hex(sent[i], sentn[i], h);
    if (strcmp(h, want)) { printf("  got  %.200s\n  want %.200s\n", h, want); return 0; }
    return 1;
}

/* the phone's side: its own IVs C0+k+i */
static int phone_iv;
static size_t phone_frame(const uint8_t *plain, size_t n, int encrypted, uint8_t *out)
{
    size_t len = encrypted ? n + 16 : n;
    out[0] = encrypted ? 0xab : 0; out[1] = (uint8_t)(len >> 8); out[2] = (uint8_t)len;
    if (encrypted) {
        int i; phone_iv++;
        for (i = 0; i < 16; i++) out[3 + i] = (uint8_t)(0xc0 + phone_iv + i);
        hc_aes_ctr(KEY, out + 3, plain, n, out + 19);
    } else memcpy(out + 3, plain, n);
    return 3 + len;
}
static size_t phone_record(uint32_t module, int32_t type, const uint8_t *data, size_t n, uint8_t *out)
{
    uint8_t r[4096];
    r[0] = '$'; r[1] = (uint8_t)(module >> 24); r[2] = (uint8_t)(module >> 16); r[3] = (uint8_t)(module >> 8); r[4] = (uint8_t)module;
    r[5] = (uint8_t)((uint32_t)type >> 24); r[6] = (uint8_t)((uint32_t)type >> 16); r[7] = (uint8_t)((uint32_t)type >> 8); r[8] = (uint8_t)type;
    r[9] = (uint8_t)(n >> 8); r[10] = (uint8_t)n; memcpy(r + 11, data, n);
    return phone_frame(r, 11 + n, 1, out);
}
/* decrypt a car control frame: plaintext out, its length */
static size_t open_frame(const uint8_t *f, size_t n, uint8_t *out)
{
    size_t len = (size_t)f[1] << 8 | f[2];
    if (len + 3 != n) return 0;
    if (f[0] == 0xab) { hc_aes_ctr(KEY, f + 3, f + 19, len - 16, out); return len - 16; }
    memcpy(out, f + 3, len); return len;
}

static dm_config base_config(void)
{
    dm_config c; memset(&c, 0, sizeof c);
    strcpy(c.self_id, "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF");
    strcpy(c.name, "测试车机 Ünï");
    strcpy(c.bt, "0A:1B:2C:3D:4E:5F"); strcpy(c.local_ip, "192.0.2.10"); strcpy(c.phone_ip, "192.0.2.20");
    strcpy(c.model, "ABCDEF01");
    c.display = 1; c.width = 1920; c.height = 720; c.video_w = 1280; c.video_h = 480; c.dpi = 240; c.fps = 30;
    c.codec = 1; c.gop = 60; c.bitrate = 8000000; strcpy(c.density, "1.5");
    c.udp_ka = 1; c.ka_retry = 160; c.platform = 0;
    return c;
}

static const dm_io IO = { cap_send, cap_note, NULL, NULL, NULL, NULL };
static const char CRYPTO_SELECT[] = "SET_PARAMETER * DMSDP/1.0\r\nCSeq: 1\r\nCryptoVer: 1\r\nCryptoSwitch: 222\r\nCryptoAlg: aes128-ctr\r\n\r\n";

static void whole_tcp_session(void)
{
    static dm_session d; dm_config c = base_config(); uint8_t in[4096], f[4096], pl[4096]; size_t n;
    seq_index = 0; phone_iv = 0; nsent = 0;
    CHECK(dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO) == 0, "init");
    n = unhex(SESSION_NEG_REQUEST, in);
    dm_session_feed(&d, in, n / 2); dm_session_feed(&d, in + n / 2, n - n / 2);      /* split */
    CHECK(sent_is(0, DM_CH_SESSION, TCP_SESSION_REPLY), "negotiation reply");
    dm_control_connected(&d, 0);
    CHECK(sent_is(1, DM_CH_CONTROL, TCP_OPTIONS), "OPTIONS");
    n = phone_frame((const uint8_t *)CRYPTO_SELECT, strlen(CRYPTO_SELECT), 0, f);
    dm_control_feed(&d, f, n, 1000000);
    CHECK(sent_is(2, DM_CH_CONTROL, TCP_CRYPTO_200) && d.encrypted, "crypto 200, then encrypted");
    {
        const char *t = "SET_PARAMETER * DMSDP/1.0\r\nCSeq: 007\r\nTimeServerPort: 40002\r\nTimeUsHigh: 1\r\nTimeUsLow: 4294967295\r\n\r\n";
        n = phone_frame((const uint8_t *)t, strlen(t), 1, f);
        dm_control_feed(&d, f, n, 1000100);
        CHECK(sent_is(3, DM_CH_CONTROL, TCP_TIME_200) && d.time_syncs == 1, "time sync 200");
    }
    n = unhex(PHONE_101, pl); n = phone_record(3, -1, pl, n, f);
    dm_control_feed(&d, f, n, 1000200);
    CHECK(sent_is(4, DM_CH_CONTROL, TCP_DEVICE_101) && d.peer_info == 1 &&
          !strcmp(d.peer_id, "FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210"), "device info 101");
    {
        char h[4200]; size_t k = open_frame(sent[4], sentn[4], pl); hex(pl + 11, k - 11, h);
        CHECK(!strcmp(h, DEVICE_101_REPLY_DISPLAY), "our 101 plaintext");
    }
    n = unhex("e80027ffff", pl); n = phone_record(3, -1, pl, n, f);
    dm_control_feed(&d, f, n, 1000300);
    CHECK(sent_is(5, DM_CH_CONTROL, TCP_DEVICE_102) && d.services_mask == 0x0027ffff, "service request -> display 102");
    CHECK(dm_send_record(&d, 1, 17, (const uint8_t *)"{\"cmdId\":\"9\"}", 13) == 0 && sent_is(6, DM_CH_CONTROL, TCP_MANAGEMENT_9), "management record");
    {
        const char *grant = "{\"ResponseAAData\":{\"NAVIGATION\":true}}";
        const char *offer = "{ \"port\":58699, \"cmdId\" : \"5\" }";
        const char *stop = "{\"navFocus\":\"HICAR_STOP\"}";
        d.c.nav_mask = 4;
        n = phone_record(1,17,(const uint8_t *)offer,strlen(offer),f);
        dm_control_feed(&d,f,n,1000301);
        CHECK(!d.nav_port, "ignore socket offer before grant");
        n = phone_record(1,514,(const uint8_t *)grant,strlen(grant),f);
        dm_control_feed(&d,f,n,1000302);
        CHECK(d.nav_granted==1, "nested 514 grant");
        n = phone_record(1,17,(const uint8_t *)offer,strlen(offer),f);
        dm_control_feed(&d,f,n,1000303);
        CHECK(d.nav_port==58699, "socket port independent of JSON order");
        n = phone_record(1,503,(const uint8_t *)stop,strlen(stop),f);
        dm_control_feed(&d,f,n,1000304);
        CHECK(d.nav_stopped, "503 stops guidance");
        d.c.nav_mask = 0;
    }
    {
        const char *t = "GET_PARAMETER * DMSDP/1.0\r\nCSeq: 3\r\n\r\n";
        n = phone_frame((const uint8_t *)t, strlen(t), 1, f);
        dm_control_feed(&d, f, n, 1000400);
        CHECK(nsent == 7 && d.peer_gets == 1, "phone keep-alive is not answered");
    }
    nsent = 0;
    dm_tick(&d, 1001000);
    CHECK(sent_is(0, DM_CH_CONTROL, TCP_KEEPALIVE_GET_2), "keep-alive GET 2");
    dm_tick(&d, 1001500);
    CHECK(nsent == 1, "no tick before the second is up");
    dm_tick(&d, 1002000);
    CHECK(sent_is(1, DM_CH_CONTROL, TCP_KEEPALIVE_GET_3), "keep-alive GET 3");
    /* display port, then silence: ten missed seconds end the keep-alive */
    {
        uint8_t dp[8]; nb_buf b; nb_buf_init(&b, dp, sizeof dp); nb_ea(&b, 101); nb_ea(&b, 50123);
        n = phone_record(5, -1, dp, b.len, f);
        dm_control_feed(&d, f, n, 1002100);
        CHECK(d.display_port == 50123, "HiSight port announced");
    }
    {
        long long t = 1003000; int k;
        for (k = 0; k < 12; k++, t += 1000) dm_tick(&d, t);
        CHECK(d.keepalive_timeout, "keep-alive timeout after 10 missed seconds");
    }
    dm_wipe(&d);
}

static void other_configs(void)
{
    static dm_session d; dm_config c = base_config(); uint8_t f[4096], pl[4096]; size_t n; char h[4200];
    /* no display: properties only 2003; a 104 gets no 102 */
    strcpy(c.name, "OpenHC"); c.display = 0;
    seq_index = 0; nsent = 0; dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO);
    dm_control_connected(&d, 0);
    n = phone_frame((const uint8_t *)CRYPTO_SELECT, strlen(CRYPTO_SELECT), 0, f); dm_control_feed(&d, f, n, 0);
    n = unhex(PHONE_101, pl); n = phone_record(3, -1, pl, n, f); dm_control_feed(&d, f, n, 0);
    n = open_frame(sent[2], sentn[2], pl); hex(pl + 11, n - 11, h);
    CHECK(!strcmp(h, DEVICE_101_REPLY_PLAIN), "101 without display");
    n = unhex("e80027ffff", pl); n = phone_record(3, -1, pl, n, f); dm_control_feed(&d, f, n, 0);
    CHECK(nsent == 3, "no display: 104 not answered");
    /* a second 101 is not answered again */
    n = unhex(PHONE_101, pl); n = phone_record(3, -1, pl, n, f); dm_control_feed(&d, f, n, 0);
    CHECK(nsent == 3 && d.peer_info == 2, "101 answered once per connection");
    dm_wipe(&d);
    /* 800x480 display, as the CMU uses */
    c = base_config(); strcpy(c.name, "OpenHC");
    c.width = c.video_w = 800; c.height = c.video_h = 480; c.dpi = 160; c.fps = 60; c.gop = 0; c.bitrate = 0; strcpy(c.density, "1.0");
    seq_index = 0; nsent = 0; dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO);
    dm_control_connected(&d, 0);
    n = phone_frame((const uint8_t *)CRYPTO_SELECT, strlen(CRYPTO_SELECT), 0, f); dm_control_feed(&d, f, n, 0);
    n = unhex(PHONE_101, pl); n = phone_record(3, -1, pl, n, f); dm_control_feed(&d, f, n, 0);
    n = open_frame(sent[2], sentn[2], pl); hex(pl + 11, n - 11, h);
    CHECK(!strcmp(h, DEVICE_101_REPLY_MIN), "101 with an 800x480 display");
    n = unhex("e800000008", pl); n = phone_record(3, -1, pl, n, f); dm_control_feed(&d, f, n, 0);
    n = open_frame(sent[3], sentn[3], pl); hex(pl + 11, n - 11, h);
    CHECK(!strcmp(h, DEVICE_102_DISPLAY_MIN), "102 for an 800x480 display");
    dm_wipe(&d);
    /* UdpKA 0 in OPTIONS */
    c = base_config(); c.udp_ka = 0; c.ka_retry = 30; c.platform = 1;
    nsent = 0; dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO); dm_control_connected(&d, 0);
    n = open_frame(sent[0], sentn[0], pl); pl[n] = 0;
    CHECK(strstr((char *)pl, "UdpKA: 0\r\nKaRetry: 30\r\n") != NULL, "UdpKA 0 / KaRetry in OPTIONS");
    n = phone_frame((const uint8_t *)CRYPTO_SELECT, strlen(CRYPTO_SELECT), 0, f); dm_control_feed(&d, f, n, 0);
    n = open_frame(sent[1], sentn[1], pl); pl[n] = 0;
    CHECK(strstr((char *)pl, "Platform: 1\r\n") != NULL, "Platform in the 200");
    dm_wipe(&d);
}

static void errors(void)
{
    static dm_session d; dm_config c = base_config(); uint8_t f[4096]; size_t n;
    const char *bad = "SET_PARAMETER * DMSDP/1.0\r\nCSeq: 1\r\nCryptoVer: 1\r\nCryptoSwitch: 111\r\nCryptoAlg: aes128-ctr\r\n\r\n";
    dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO); dm_control_connected(&d, 0);
    n = phone_frame((const uint8_t *)bad, strlen(bad), 0, f);
    CHECK(dm_control_feed(&d, f, n, 0) == -1 && d.failed, "unsupported crypto switch refused");
    dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO); dm_control_connected(&d, 0);
    n = phone_frame((const uint8_t *)"x", 1, 1, f);
    CHECK(dm_control_feed(&d, f, n, 0) == -1, "encrypted frame before the selection refused");
    dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO);
    CHECK(dm_session_feed(&d, (const uint8_t *)"\x7f\x81\x82\x01\x02\x00\x00", 7) == -1, "bad business-20 negotiation refused");
    dm_init(&d, &c, KEY, 40001, seq_rand, NULL, &IO); dm_control_connected(&d, 0);
    n = phone_frame((const uint8_t *)CRYPTO_SELECT, strlen(CRYPTO_SELECT), 0, f); dm_control_feed(&d, f, n, 0);
    {
        uint8_t junk[] = { 0x01, 0x02, 0x03, 0x04 };
        n = phone_frame(junk, 4, 1, f);
        CHECK(dm_control_feed(&d, f, n, 0) == 0 && d.unrecognized == 1, "unrecognised binary payload skipped");
        const char *t = "PLAY * DMSDP/1.0\r\nCSeq: 5\r\n\r\n";
        n = phone_frame((const uint8_t *)t, strlen(t), 1, f);
        CHECK(dm_control_feed(&d, f, n, 0) == 0 && !d.failed, "unknown request logged, not fatal");
    }
    dm_wipe(&d);
}

static void ctr(void)
{
    uint8_t iv[16], o[64], w[80]; char h[200]; const char *p37 = "OpenHC synthetic DMSDP vector 37 B!!!";
    uint8_t z[48] = { 0 };
    memset(iv, 0, 16); memcpy(o, iv, 16); hc_aes_ctr(KEY, iv, (const uint8_t *)p37, 37, o + 16); hex(o, 53, h);
    CHECK(!strcmp(h, CTR_IV_ZERO), "CTR, IV 0");
    /* The cross vectors' first block is checked (as OpenHC does); the later blocks must follow
     * the 128-bit big-endian counter: block 2 of the low-64 case uses counter 00..01 00..00,
     * of the full-wrap case 00..00. */
    memset(iv, 0, 8); memset(iv + 8, 0xff, 8); memcpy(o, iv, 16); hc_aes_ctr(KEY, iv, z, 48, o + 16); unhex(CTR_IV_LOW64_CARRY, w);
    CHECK(!memcmp(o, w, 32), "CTR, carry from the low 64 bits: first block");
    {
        uint8_t c2[16] = { 0, 0, 0, 0, 0, 0, 0, 1 }, b2[16];
        hc_aes_ctr(KEY, c2, z, 16, b2);
        CHECK(!memcmp(o + 32, b2, 16), "CTR, carry from the low 64 bits: second block counter 00..01 00..00");
    }
    memset(iv, 0xff, 16); memcpy(o, iv, 16); hc_aes_ctr(KEY, iv, z, 48, o + 16); unhex(CTR_IV_FULL_WRAP, w);
    CHECK(!memcmp(o, w, 32), "CTR, full wrap: first block");
    {
        uint8_t c2[16] = { 0 }, b2[16];
        hc_aes_ctr(KEY, c2, z, 16, b2);
        CHECK(!memcmp(o + 32, b2, 16), "CTR, full wrap: second block counter 00..00");
    }
}

int main(void)
{
    ctr();
    whole_tcp_session();
    other_configs();
    errors();
    printf("dmsdp: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
