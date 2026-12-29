/* SPDX-License-Identifier: AGPL-3.0-or-later
 * hc_crypto.c against published RFC vectors and against vectors/crypto-cross.txt
 * (Python cryptography / OpenSSL results, see vectors/make_crypto_vectors.py).
 * Run from the repository root. */
#include "hc_crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static size_t unhex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    if (!strcmp(s, "-")) return 0;
    while (s[0] && s[1] && n < cap) { unsigned x; sscanf(s, "%2x", &x); out[n++] = (uint8_t)x; s += 2; }
    return n;
}

static void rfc(void)
{
    uint8_t k[32], u[32], o[32], want[32], ikm[22], salt[13], info[10], okm[42], w42[42];
    size_t i;
    /* RFC 7748 5.2, first test */
    unhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", k, 32);
    unhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", u, 32);
    unhex("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552", want, 32);
    CHECK(hc_x25519(o, k, u) == 0 && !memcmp(o, want, 32), "RFC 7748 X25519");
    /* small-order point: all-zero result is refused */
    memset(u, 0, 32);
    CHECK(hc_x25519(o, k, u) == -1, "X25519 rejects the zero point");
    /* RFC 5869 A.1 */
    memset(ikm, 0x0b, sizeof ikm);
    for (i = 0; i < sizeof salt; i++) salt[i] = (uint8_t)i;
    for (i = 0; i < sizeof info; i++) info[i] = (uint8_t)(0xf0 + i);
    unhex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865", w42, 42);
    CHECK(hc_hkdf_sha256(ikm, 22, salt, 13, info, 10, okm, 42) == 0 && !memcmp(okm, w42, 42), "RFC 5869 A.1");
}

static void cross(const char *path)
{
    static uint8_t a[512], b[512], c[512], d[512], e[600], o[600];
    char line[8192]; int n = 0;
    FILE *f = fopen(path, "r");
    CHECK(f != NULL, "open %s", path);
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *t[8]; int k = 0; char *s = strtok(line, " \n");
        while (s && k < 8) { t[k++] = s; s = strtok(NULL, " \n"); }
        n++;
        if (!strcmp(t[0], "ed") && k == 5) {
            size_t ml = unhex(t[2], b, sizeof b);
            uint8_t pk[32], sig[64];
            unhex(t[1], a, 32); unhex(t[3], c, 32); unhex(t[4], d, 64);
            CHECK(hc_ed25519_public(pk, a) == 0 && !memcmp(pk, c, 32), "ed public line %d", n);
            CHECK(hc_ed25519_sign(sig, b, ml, a) == 0 && !memcmp(sig, d, 64), "ed sign line %d", n);
            CHECK(hc_ed25519_verify(d, b, ml, c) == 1, "ed verify line %d", n);
            d[n % 64] ^= 1;
            CHECK(hc_ed25519_verify(d, b, ml, c) == 0, "ed tampered signature line %d", n);
            d[n % 64] ^= 1;
            if (ml) { b[0] ^= 0x80; CHECK(hc_ed25519_verify(d, b, ml, c) == 0, "ed tampered message line %d", n); }
        } else if (!strcmp(t[0], "x25519") && k == 4) {
            int want_zero = !strcmp(t[3], "-");
            unhex(t[1], a, 32); unhex(t[2], b, 32); unhex(t[3], c, 32);
            if (want_zero) CHECK(hc_x25519(o, a, b) == -1, "x25519 zero line %d", n);
            else CHECK(hc_x25519(o, a, b) == 0 && !memcmp(o, c, 32), "x25519 line %d", n);
        } else if (!strcmp(t[0], "gcm") && k == 6) {
            size_t kl = unhex(t[1], a, 32), nl = unhex(t[2], b, 16), al = unhex(t[3], c, 64);
            size_t pl = unhex(t[4], d, sizeof d), cl = unhex(t[5], e, sizeof e);
            CHECK(cl == pl + 16, "gcm length line %d", n);
            CHECK(hc_gcm_encrypt(a, kl, b, nl, c, al, d, pl, o) == 0 && !memcmp(o, e, cl), "gcm encrypt line %d", n);
            CHECK(hc_gcm_decrypt(a, kl, b, nl, c, al, e, cl, o) == 0 && !memcmp(o, d, pl), "gcm decrypt line %d", n);
            e[cl - 1] ^= 1;
            CHECK(hc_gcm_decrypt(a, kl, b, nl, c, al, e, cl, o) == -1, "gcm bad tag line %d", n);
        } else if (!strcmp(t[0], "hkdf") && k == 6) {
            size_t il = unhex(t[1], a, sizeof a), sl = unhex(t[2], b, 32), fl = unhex(t[3], c, 64);
            size_t len = (size_t)atoi(t[4]);
            unhex(t[5], d, sizeof d);
            CHECK(hc_hkdf_sha256(a, il, b, sl, c, fl, o, len) == 0 && !memcmp(o, d, len), "hkdf line %d", n);
        } else if (!strcmp(t[0], "hmac") && k == 4) {
            size_t kl = unhex(t[1], a, sizeof a), ml = unhex(t[2], b, sizeof b);
            unhex(t[3], c, 32);
            CHECK(hc_hmac_sha256(a, kl, b, ml, o) == 0 && !memcmp(o, c, 32), "hmac line %d", n);
        } else if (!strcmp(t[0], "modp") && k == 4) {
            size_t bl = unhex(t[1], a, sizeof a), el = unhex(t[2], b, sizeof b);
            unhex(t[3], c, 384);
            CHECK(hc_modp_pow(a, bl, b, el, o) == 0 && !memcmp(o, c, 384), "modp line %d", n);
            CHECK(hc_modp_valid(c, 384) == 1, "modp valid line %d", n);
        } else {
            CHECK(0, "unknown line %d", n);
        }
    }
    fclose(f);
}

static void modp_edges(void)
{
    /* p from hc_crypto.c's RFC 3526 group: check the bounds 1 < v < p - 1 exactly */
    static const char P[] =
        "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
        "020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
        "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
        "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
        "98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB"
        "9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
        "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718"
        "3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33"
        "A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
        "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864"
        "D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2"
        "08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";
    uint8_t v[385], o[384], one = 1;
    memset(v, 0, sizeof v);
    CHECK(!hc_modp_valid(v, 384), "0 is invalid");
    v[383] = 1; CHECK(!hc_modp_valid(v, 384), "1 is invalid");
    v[383] = 2; CHECK(hc_modp_valid(v, 384), "2 is valid");
    unhex(P, v, 384);
    CHECK(!hc_modp_valid(v, 384), "p is invalid");
    v[383] = 0xfe; CHECK(!hc_modp_valid(v, 384), "p - 1 is invalid");
    CHECK(hc_modp_pow(v, 384, &one, 1, o) == 0 && !memcmp(o, v, 384), "(p - 1)^1 = p - 1");
    v[383] = 0xfd; CHECK(hc_modp_valid(v, 384), "p - 2 is valid");
    memset(v, 0xff, 384); CHECK(!hc_modp_valid(v, 384), "2^3072 - 1 is invalid");
    CHECK(!hc_modp_valid(v, 385), "longer than 384 bytes is invalid");
}

int main(void)
{
    rfc();
    cross("au/hicar/vectors/crypto-cross.txt");
    modp_edges();
    printf("hc_crypto: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
