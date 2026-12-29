/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Host tests for nearby.c against the published synthetic vectors
 * (see vectors/README.md). Build and run: sh au/hicar/build.sh test */
#include "nearby.h"
#include "sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int pass, fail;
#define CHECK(cond, ...) do { if (cond) pass++; else { fail++; printf("  FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static size_t unhex(const char *h, uint8_t *out, size_t cap)
{
    size_t n = strlen(h) / 2, i;
    if (n > cap) abort();
    for (i = 0; i < n; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); out[i] = (uint8_t)v; }
    return n;
}

static int eq_hex(const uint8_t *p, size_t n, const char *want)
{
    char *got = malloc(2 * n + 1); int ok;
    nb_hex(p, n, 0, got);
    ok = strcmp(got, want) == 0;
    if (!ok) printf("\n    got  %s\n    want %s\n", got, want);
    free(got);
    return ok;
}

/* OpenHC TestSupport.kt (synthetic) */
#define CAR_INFO_1 "68776e65617262795b000100000101000001010103abcdef0201010320cd1c73f369c5fe0b80808d3d0335eaf7d99b2ab9fe15403dc621c166fbadcb6f0406021122334455060e3139322e3136382e36362e3132330704419c0000"
#define CAR_INFO_2 "68776e65617262795b00010000010100000101010312345602017803208b0b8b908b3f4a710d3e64ac50d1b5888415bcb858abc4326990a99d0c12410e04060a1b2c3d4e5f060e31302e3132332e3230302e3235340704ffff0000"
#define DEVICE_ID_1 "CD1C73F369C5FE0B80808D3D0335EAF7D99B2AB9FE15403DC621C166FBADCB6F"
#define DEVICE_ID_2 "8B0B8B908B3F4A710D3E64AC50D1B5888415BCB858ABC4326990A99D0C12410E"
#define DEVICE_ID_1_UNAVAILABLE "091663FE36C73520BF769477343DCE2970328C50E05D70EEE1E91A618985D79B"
#define CONNECT_ID_123456 "7f808080888f863132333435364aac"
#define PHONE_FIRST "7f8080801b81818105838d3031323334353637383941420085810290db30313233343536373839414243444546303132" \
    "333435363738394142434445463031323334353637383941424344454630313233343536373839414243444546262630" \
    "26263026264645444342413938373635343332313026263192a7303132333435363738393a3b3c3d3e3f404142434445" \
    "464748494a4b4c4d4e4f50515253545556343b"
#define CAR_REPLY_PLAIN "7f808080c882810284c04344314337334633363943354645304238303830384433443033333545414637443939423241" \
    "4239464531353430334443363231433136364642414443423646868100b0ab"
#define PHONE_TLV8 "7f80808093889130323a36363a37373a38383a39393a4141db21"
#define CAR_TLV7_SEED_A "7f80818a8188a1a2a3a4a5a6a7a89382d20f1f19e2360d99f9b1b4194f14b8522fd49368"
#define PAYLOAD_AUTH_REQ "838d86938968696361724175746881"
#define PAYLOAD_REJECT "848b81808695856f7468657280"

static void ident(nb_identity *id, const char *model8, const char *bt)
{
    if (nb_parse_model(model8, id) || nb_parse_bt(bt, id->bt)) abort();
}

static void test_sha(void)
{
    static const char m448[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    uint8_t d[32];
    sha256("abc", 3, d);
    CHECK(eq_hex(d, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256 abc");
    sha256("", 0, d);
    CHECK(eq_hex(d, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256 empty");
    sha256(m448, 56, d);   /* FIPS 180-2 448-bit message: padding spills into a second block */
    CHECK(eq_hex(d, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"), "sha256 448-bit");
}

static void test_ea(void)
{
    static const struct { uint32_t v; const char *h; } t[] = {
        {0,"80"},{1,"81"},{2,"82"},{127,"ff"},{128,"0081"},{155,"1b81"},{300,"2c82"},{16383,"7fff"},
        {16384,"000081"},{65535,"7f7f83"},{2097151,"7f7fff"},{2097152,"00000081"},{268435455,"7f7f7fff"},
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        uint8_t s[8], in[8]; nb_buf b; uint32_t v = 0; size_t n;
        nb_buf_init(&b, s, sizeof s); nb_ea(&b, t[i].v);
        CHECK(!b.err && eq_hex(s, b.len, t[i].h), "ea encode %u", t[i].v);
        n = unhex(t[i].h, in, sizeof in);
        CHECK(nb_ea_decode(in, n, &v) == (int)n && v == t[i].v, "ea decode %s", t[i].h);
        CHECK(nb_ea_decode(in, n - 1, &v) == 0, "ea short %s", t[i].h);
    }
    {
        uint8_t bad[5] = { 1, 2, 3, 4, 5 }; uint32_t v;
        CHECK(nb_ea_decode(bad, 5, &v) == -1, "ea unterminated");
    }
}

static void test_wire_vectors(void)
{
    FILE *f = fopen("au/hicar/vectors/wire-vectors.txt", "r");
    char line[2048]; int lines = 0;
    CHECK(f != NULL, "open wire-vectors.txt (run from the repository root)");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *a = strtok(line, " \t\r\n"), *b = strtok(NULL, " \t\r\n"), *c = strtok(NULL, " \t\r\n");
        uint8_t pl[512], fr[600], out[600]; size_t pn = 0, fn, on; nb_frame fd; int k;
        unsigned type;
        if (!a || !b) continue;
        type = (unsigned)strtoul(a, NULL, 10);
        if (!c) c = b; else pn = unhex(b, pl, sizeof pl);
        fn = unhex(c, fr, sizeof fr);
        on = nb_frame_encode(type, pl, pn, out, sizeof out);
        CHECK(on == fn && memcmp(out, fr, fn) == 0, "wire vector encode line %d", lines + 1);
        k = nb_frame_decode(fr, fn, &fd);
        CHECK(k == (int)fn && fd.type == type && fd.flag == 0 && fd.plen == pn &&
              (pn == 0 || memcmp(fd.payload, pl, pn) == 0), "wire vector decode line %d", lines + 1);
        CHECK(nb_frame_decode(fr, fn - 1, &fd) == 0, "wire vector incomplete line %d", lines + 1);
        fr[fn - 1] ^= 1;
        CHECK(nb_frame_decode(fr, fn, &fd) == -1, "wire vector bad crc line %d", lines + 1);
        lines++;
    }
    fclose(f);
    CHECK(lines == 42, "42 wire vectors, read %d", lines);
}

static void test_identity(void)
{
    nb_identity id; uint8_t d[32], ci[NB_CARINFO_LEN]; char h[65];
    ident(&id, "ABCDEF01", "02:11:22:33:44:55");
    nb_device_id(&id, d); nb_hex(d, 32, 1, h);
    CHECK(strcmp(h, DEVICE_ID_1) == 0, "deviceId 1: %s", h);
    CHECK(nb_carinfo(&id, "192.168.66.123", 40001, ci) == 0 && eq_hex(ci, sizeof ci, CAR_INFO_1), "carInfo 1");
    ident(&id, "12345678", "0A:1B:2C:3D:4E:5F");
    nb_device_id(&id, d); nb_hex(d, 32, 1, h);
    CHECK(strcmp(h, DEVICE_ID_2) == 0, "deviceId 2: %s", h);
    CHECK(nb_carinfo(&id, "10.123.200.254", 65535, ci) == 0 && eq_hex(ci, sizeof ci, CAR_INFO_2), "carInfo 2");
    /* 14.16: announce one address, keep the deviceId of another */
    ident(&id, "ABCDEF01", "0C:D9:C1:C0:05:3F");
    CHECK(id.id_bt_set == 0, "parse_model clears identity_bt");
    CHECK(nb_parse_bt("02:11:22:33:44:55", id.id_bt) == 0, "identity_bt parsed");
    id.id_bt_set = 1;
    nb_device_id(&id, d); nb_hex(d, 32, 1, h);
    CHECK(strcmp(h, DEVICE_ID_1) == 0, "deviceId from identity_bt: %s", h);
    CHECK(nb_carinfo(&id, "192.168.66.123", 40001, ci) == 0, "carInfo with identity_bt");
    CHECK(ci[29 - 2] == 3 && ci[29 - 1] == 32 && memcmp(ci + 29, d, 32) == 0, "carInfo tlv 3 = identity deviceId");
    CHECK(ci[61] == 4 && ci[62] == 6 && eq_hex(ci + 63, 6, "0cd9c1c0053f"), "carInfo tlv 4 = announced bt");
    ident(&id, "ABCDEF01", "02:00:00:00:00:00");
    nb_device_id(&id, d); nb_hex(d, 32, 1, h);
    CHECK(strcmp(h, DEVICE_ID_1_UNAVAILABLE) == 0, "deviceId unavailable: %s", h);
    CHECK(nb_carinfo(&id, "192.168.66.12", 1, ci) == -1, "carInfo rejects a 13-char IP");
    CHECK(nb_carinfo(&id, "192.168.066.12", 1, ci) == -1, "carInfo rejects a leading zero");
    CHECK(nb_carinfo(&id, "192.168.66.123", 0, ci) == -1, "carInfo rejects port 0");
    CHECK(nb_parse_model("0004800", &id) == -1 && nb_parse_model("0004800g", &id) == -1, "bad model text");
    CHECK(nb_parse_bt("02:11:22:33:44", id.bt) == -1 && nb_parse_bt("02-11-22-33-44-55", id.bt) == -1, "bad bt text");
}

static void test_handshake(void)
{
    nb_identity id; uint8_t in[512], pay[512], out[600]; size_t n, on; nb_frame f; nb_buf r; nb_cm_info info;
    nb_sock_req req;
    ident(&id, "ABCDEF01", "02:11:22:33:44:55");

    on = nb_frame_encode(0, (const uint8_t *)"\x8f\x86" "123456", 8, out, sizeof out);
    CHECK(eq_hex(out, on, CONNECT_ID_123456), "connectId frame");

    n = unhex(PHONE_FIRST, in, sizeof in);
    CHECK(nb_frame_decode(in, n, &f) == (int)n && f.type == 0 && f.flag == 0, "phone first frame");
    nb_buf_init(&r, pay, sizeof pay);
    CHECK(nb_cm_answer(f.payload, f.plen, &id, 1, &r, &info) == 0, "answer phone first");
    CHECK(info.version == 5 && info.enc_request == 2 && info.summary && !info.bt_request && info.unknown == 2,
          "first frame info v=%ld enc=%ld unknown=%d", info.version, info.enc_request, info.unknown);
    on = nb_frame_encode(0, pay, r.len, out, sizeof out);
    CHECK(eq_hex(out, on, CAR_REPLY_PLAIN), "decline answer = OpenHC plaintext reply");

    nb_buf_init(&r, pay, sizeof pay);
    nb_cm_answer(f.payload, f.plen, &id, 0, &r, &info);
    CHECK(r.len == 72 && pay[r.len - 1] == 2, "echo mode answers TLV6{02}");

    n = unhex(PHONE_TLV8, in, sizeof in);
    CHECK(nb_frame_decode(in, n, &f) == (int)n, "phone TLV8 frame");
    nb_buf_init(&r, pay, sizeof pay);
    CHECK(nb_cm_answer(f.payload, f.plen, &id, 1, &r, &info) == 0 && r.len == 0 && info.unknown == 0,
          "TLV8 needs no answer");

    n = unhex("7f80808082" "8780", in, sizeof in);   /* empty TLV7 asks for our address */
    {
        uint16_t c = nb_crc16_arc(in, n); in[n++] = (uint8_t)c; in[n++] = (uint8_t)(c >> 8);
    }
    CHECK(nb_frame_decode(in, n, &f) == (int)n, "TLV7 frame");
    nb_buf_init(&r, pay, sizeof pay);
    nb_cm_answer(f.payload, f.plen, &id, 1, &r, &info);
    CHECK(info.bt_request && eq_hex(pay, r.len, "8891" "30323a31313a32323a33333a34343a3535"), "TLV7 -> TLV8 bt text");

    n = unhex(CAR_TLV7_SEED_A, in, sizeof in);
    CHECK(nb_frame_decode(in, n, &f) == (int)n && (f.flag & 1) && f.flaglen == 10 &&
          f.flagval[0] == 0x81 && f.flagval[1] == 0x88 && f.flagval[2] == 0xa1, "encrypted frame header");

    n = unhex(PAYLOAD_AUTH_REQ, in, sizeof in);
    {
        size_t pos = 0; nb_item it;
        CHECK(nb_tlv_next(in, n, &pos, &it) == 1 && it.tag == 3, "auth request TLV3");
        CHECK(nb_sock_parse(it.v, it.n, &req) == 0 && req.channel == 6 && req.business == 19 &&
              req.taglen == 9 && memcmp(req.tag, "hicarAuth", 9) == 0 && req.protocol == 1 && !req.has_uuid,
              "parse auth request");
        /* OpenHC NearbySessionTest: the auth request accepted on port 40001 */
        nb_buf_init(&r, pay, sizeof pay);
        nb_sock_accept(&req, 40001, &r);
        CHECK(!r.err && eq_hex(pay, r.len, "84918041388286938968696361724175746881"), "accept = OpenHC accept payload (port 40001)");
    }
    req.channel = 6; req.business = 21; req.tag = (const uint8_t *)"other"; req.taglen = 5; req.protocol = 1;
    nb_buf_init(&r, pay, sizeof pay);
    nb_sock_reject(&req, &r);
    CHECK(!r.err && eq_hex(pay, r.len, PAYLOAD_REJECT), "reject = OpenHC reject payload");
    CHECK(nb_sock_parse((const uint8_t *)"\x86\x93\x85x", 4, &req) == -1, "truncated socket request");
}

int main(void)
{
    test_sha();
    test_ea();
    test_wire_vectors();
    test_identity();
    test_handshake();
    printf("nearby: %d passed, %d failed\n", pass, fail);
    return fail != 0;
}
