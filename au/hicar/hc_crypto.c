/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * See hc_crypto.h. Ed25519 follows RFC 8032 section 5.1 (extended coordinates,
 * the unified addition formula from 5.1.4 also used for doubling); X25519 is
 * the RFC 7748 section 5 Montgomery ladder. Both reduce every field operation
 * with mbedtls_mpi_mod_mpi, which is slow but simple: a signature costs a few
 * tens of milliseconds on the CMU.
 */
#include "hc_crypto.h"
#include <string.h>
#include "mbedtls/aes.h"
#include "mbedtls/bignum.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"

void hc_wipe(void *p, size_t n)
{
    volatile uint8_t *v = p;
    while (n--) *v++ = 0;
}

void hc_sha256(const uint8_t *p, size_t n, uint8_t out[32])
{
    mbedtls_sha256(p, n, out, 0);
}

int hc_hmac_sha256(const uint8_t *key, size_t kn, const uint8_t *msg, size_t n, uint8_t out[32])
{
    static const uint8_t zero = 0;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return md && mbedtls_md_hmac(md, kn ? key : &zero, kn, msg, n, out) == 0 ? 0 : -1;
}

int hc_hkdf_sha256(const uint8_t *ikm, size_t ikmn, const uint8_t *salt, size_t saltn,
                   const uint8_t *info, size_t infon, uint8_t *out, size_t outn)
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return md && mbedtls_hkdf(md, saltn ? salt : NULL, saltn, ikm, ikmn, info, infon, out, outn) == 0 ? 0 : -1;
}

int hc_gcm_encrypt(const uint8_t *key, size_t keyn, const uint8_t *nonce, size_t noncen,
                   const uint8_t *aad, size_t aadn, const uint8_t *plain, size_t n, uint8_t *out)
{
    mbedtls_gcm_context g; int r;
    mbedtls_gcm_init(&g);
    r = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, (unsigned)keyn * 8);
    if (!r) r = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, nonce, noncen, aad, aadn, plain, out, 16, out + n);
    mbedtls_gcm_free(&g);
    return r ? -1 : 0;
}

int hc_gcm_decrypt(const uint8_t *key, size_t keyn, const uint8_t *nonce, size_t noncen,
                   const uint8_t *aad, size_t aadn, const uint8_t *in, size_t n, uint8_t *out)
{
    mbedtls_gcm_context g; int r;
    if (n < 16 || !noncen || (keyn != 16 && keyn != 24 && keyn != 32)) return -1;
    mbedtls_gcm_init(&g);
    r = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, (unsigned)keyn * 8);
    if (!r) r = mbedtls_gcm_auth_decrypt(&g, n - 16, nonce, noncen, aad, aadn, in + n - 16, 16, in, out);
    mbedtls_gcm_free(&g);
    return r ? -1 : 0;
}

int hc_aes_ctr(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out)
{
    mbedtls_aes_context a; unsigned char ctr[16], block[16]; size_t off = 0; int r;
    memcpy(ctr, iv, 16);
    mbedtls_aes_init(&a);
    r = mbedtls_aes_setkey_enc(&a, key, 128);
    if (!r) r = mbedtls_aes_crypt_ctr(&a, n, &off, ctr, block, in, out);
    mbedtls_aes_free(&a);
    hc_wipe(block, sizeof block);
    return r ? -1 : 0;
}

/* ---- RFC 3526 group 15 ------------------------------------------------------------- */
static const char P3072[] =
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

int hc_modp_pow(const uint8_t *base, size_t bn, const uint8_t *exp, size_t en, uint8_t out[HC_MODP_LEN])
{
    mbedtls_mpi p, b, e, x; int r;
    mbedtls_mpi_init(&p); mbedtls_mpi_init(&b); mbedtls_mpi_init(&e); mbedtls_mpi_init(&x);
    r = mbedtls_mpi_read_string(&p, 16, P3072);
    if (!r) r = mbedtls_mpi_read_binary(&b, base, bn);
    if (!r) r = mbedtls_mpi_mod_mpi(&b, &b, &p);
    if (!r) r = mbedtls_mpi_read_binary(&e, exp, en);
    if (!r) r = mbedtls_mpi_exp_mod(&x, &b, &e, &p, NULL);
    if (!r) r = mbedtls_mpi_write_binary(&x, out, HC_MODP_LEN);
    mbedtls_mpi_free(&p); mbedtls_mpi_free(&b); mbedtls_mpi_free(&e); mbedtls_mpi_free(&x);
    return r ? -1 : 0;
}

int hc_modp_valid(const uint8_t *v, size_t n)
{
    mbedtls_mpi p, x; int ok = 0;
    if (n > HC_MODP_LEN) return 0;
    mbedtls_mpi_init(&p); mbedtls_mpi_init(&x);
    if (!mbedtls_mpi_read_string(&p, 16, P3072) && !mbedtls_mpi_sub_int(&p, &p, 1) &&
        !mbedtls_mpi_read_binary(&x, v, n))
        ok = mbedtls_mpi_cmp_int(&x, 1) > 0 && mbedtls_mpi_cmp_mpi(&x, &p) < 0;
    mbedtls_mpi_free(&p); mbedtls_mpi_free(&x);
    return ok;
}

/* ---- GF(2^255 - 19) ------------------------------------------------------------------
 * A small context carries the prime and a sticky error flag (an allocation failure in any
 * mpi call), so the curve code below reads like the RFC formulas. */
typedef struct { mbedtls_mpi p, t; int err; } fe_ctx;

static void fe_begin(fe_ctx *c)
{
    mbedtls_mpi_init(&c->p); mbedtls_mpi_init(&c->t); c->err = 0;
    /* p = 2^255 - 19 */
    if (mbedtls_mpi_lset(&c->p, 1) || mbedtls_mpi_shift_l(&c->p, 255) || mbedtls_mpi_sub_int(&c->p, &c->p, 19)) c->err = 1;
}
static void fe_end(fe_ctx *c) { mbedtls_mpi_free(&c->p); mbedtls_mpi_free(&c->t); }
#define FE(call) do { if ((call) != 0) c->err = 1; } while (0)
static void fmul(fe_ctx *c, mbedtls_mpi *r, const mbedtls_mpi *a, const mbedtls_mpi *b)
{ FE(mbedtls_mpi_mul_mpi(&c->t, a, b)); FE(mbedtls_mpi_mod_mpi(r, &c->t, &c->p)); }
static void fadd(fe_ctx *c, mbedtls_mpi *r, const mbedtls_mpi *a, const mbedtls_mpi *b)
{ FE(mbedtls_mpi_add_mpi(&c->t, a, b)); FE(mbedtls_mpi_mod_mpi(r, &c->t, &c->p)); }
static void fsub(fe_ctx *c, mbedtls_mpi *r, const mbedtls_mpi *a, const mbedtls_mpi *b)
{ FE(mbedtls_mpi_sub_mpi(&c->t, a, b)); FE(mbedtls_mpi_mod_mpi(r, &c->t, &c->p)); }
static void fmuli(fe_ctx *c, mbedtls_mpi *r, const mbedtls_mpi *a, mbedtls_mpi_uint k)
{ FE(mbedtls_mpi_mul_int(&c->t, a, k)); FE(mbedtls_mpi_mod_mpi(r, &c->t, &c->p)); }
static void finv(fe_ctx *c, mbedtls_mpi *r, const mbedtls_mpi *a) { FE(mbedtls_mpi_inv_mod(r, a, &c->p)); }

/* ---- X25519 ----------------------------------------------------------------------------- */
int hc_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    fe_ctx cc, *c = &cc;
    mbedtls_mpi x1, x2, z2, x3, z3, A, AA, B, BB, E, C, D, DA, CB;
    mbedtls_mpi *v[] = { &x1, &x2, &z2, &x3, &z3, &A, &AA, &B, &BB, &E, &C, &D, &DA, &CB };
    uint8_t k[32], u[32]; unsigned swap = 0; int t, i, zero = 1;
    memcpy(k, scalar, 32); k[0] &= 248; k[31] &= 127; k[31] |= 64;
    memcpy(u, point, 32); u[31] &= 127;
    fe_begin(c);
    for (i = 0; i < 14; i++) mbedtls_mpi_init(v[i]);
    FE(mbedtls_mpi_read_binary_le(&x1, u, 32)); FE(mbedtls_mpi_mod_mpi(&x1, &x1, &c->p));
    FE(mbedtls_mpi_lset(&x2, 1)); FE(mbedtls_mpi_lset(&z2, 0));
    FE(mbedtls_mpi_copy(&x3, &x1)); FE(mbedtls_mpi_lset(&z3, 1));
    for (t = 254; t >= 0; t--) {
        unsigned kt = (k[t >> 3] >> (t & 7)) & 1;
        swap ^= kt;
        FE(mbedtls_mpi_safe_cond_swap(&x2, &x3, (unsigned char)swap));
        FE(mbedtls_mpi_safe_cond_swap(&z2, &z3, (unsigned char)swap));
        swap = kt;
        fadd(c, &A, &x2, &z2); fmul(c, &AA, &A, &A);
        fsub(c, &B, &x2, &z2); fmul(c, &BB, &B, &B);
        fsub(c, &E, &AA, &BB);
        fadd(c, &C, &x3, &z3); fsub(c, &D, &x3, &z3);
        fmul(c, &DA, &D, &A); fmul(c, &CB, &C, &B);
        fadd(c, &x3, &DA, &CB); fmul(c, &x3, &x3, &x3);
        fsub(c, &z3, &DA, &CB); fmul(c, &z3, &z3, &z3); fmul(c, &z3, &z3, &x1);
        fmul(c, &x2, &AA, &BB);
        fmuli(c, &z2, &E, 121665); fadd(c, &z2, &z2, &AA); fmul(c, &z2, &z2, &E);
    }
    FE(mbedtls_mpi_safe_cond_swap(&x2, &x3, (unsigned char)swap));
    FE(mbedtls_mpi_safe_cond_swap(&z2, &z3, (unsigned char)swap));
    if (mbedtls_mpi_cmp_int(&z2, 0) == 0) { FE(mbedtls_mpi_lset(&x2, 0)); }   /* 0^(p-2) = 0 */
    else { finv(c, &z2, &z2); fmul(c, &x2, &x2, &z2); }
    FE(mbedtls_mpi_write_binary_le(&x2, out, 32));
    for (i = 0; i < 14; i++) mbedtls_mpi_free(v[i]);
    i = c->err; fe_end(c);
    hc_wipe(k, sizeof k);
    for (t = 0; t < 32; t++) if (out[t]) zero = 0;
    return i || zero ? -1 : 0;
}

int hc_x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t nine[32] = { 9 };
    return hc_x25519(out, scalar, nine);
}

/* ---- Ed25519 ---------------------------------------------------------------------------- */
typedef struct { mbedtls_mpi X, Y, Z, T; } ge;
static void ge_init(ge *g) { mbedtls_mpi_init(&g->X); mbedtls_mpi_init(&g->Y); mbedtls_mpi_init(&g->Z); mbedtls_mpi_init(&g->T); }
static void ge_free(ge *g) { mbedtls_mpi_free(&g->X); mbedtls_mpi_free(&g->Y); mbedtls_mpi_free(&g->Z); mbedtls_mpi_free(&g->T); }
static void ge_copy(fe_ctx *c, ge *r, const ge *a)
{ FE(mbedtls_mpi_copy(&r->X, &a->X)); FE(mbedtls_mpi_copy(&r->Y, &a->Y)); FE(mbedtls_mpi_copy(&r->Z, &a->Z)); FE(mbedtls_mpi_copy(&r->T, &a->T)); }
static void ge_zero(fe_ctx *c, ge *r)
{ FE(mbedtls_mpi_lset(&r->X, 0)); FE(mbedtls_mpi_lset(&r->Y, 1)); FE(mbedtls_mpi_lset(&r->Z, 1)); FE(mbedtls_mpi_lset(&r->T, 0)); }

/* Curve constants: d2 = 2d, with d = -121665/121666; the base point B. */
typedef struct { fe_ctx f; mbedtls_mpi d, d2, sqrtm1, L; ge B; } ed_ctx;

static void ed_begin(ed_ctx *e)
{
    fe_ctx *c = &e->f; mbedtls_mpi n, x;
    fe_begin(c);
    mbedtls_mpi_init(&e->d); mbedtls_mpi_init(&e->d2); mbedtls_mpi_init(&e->sqrtm1); mbedtls_mpi_init(&e->L);
    ge_init(&e->B); mbedtls_mpi_init(&n); mbedtls_mpi_init(&x);
    /* d = -121665 * inv(121666) */
    FE(mbedtls_mpi_lset(&n, 121666)); finv(c, &n, &n);
    FE(mbedtls_mpi_lset(&x, 121665)); FE(mbedtls_mpi_sub_mpi(&x, &c->p, &x));
    fmul(c, &e->d, &x, &n); fadd(c, &e->d2, &e->d, &e->d);
    /* sqrt(-1) = 2^((p-1)/4) */
    FE(mbedtls_mpi_sub_int(&n, &c->p, 1)); FE(mbedtls_mpi_shift_r(&n, 2));
    FE(mbedtls_mpi_lset(&x, 2)); FE(mbedtls_mpi_exp_mod(&e->sqrtm1, &x, &n, &c->p, NULL));
    /* L = 2^252 + 27742317777372353535851937790883648493 */
    FE(mbedtls_mpi_read_string(&e->L, 16, "1000000000000000000000000000000014DEF9DEA2F79CD65812631A5CF5D3ED"));
    /* B: y = 4/5, x even (RFC 8032 values) */
    FE(mbedtls_mpi_read_string(&e->B.X, 16, "216936D3CD6E53FEC0A4E231FDD6DC5C692CC7609525A7B2C9562D608F25D51A"));
    FE(mbedtls_mpi_read_string(&e->B.Y, 16, "6666666666666666666666666666666666666666666666666666666666666658"));
    FE(mbedtls_mpi_lset(&e->B.Z, 1)); fmul(c, &e->B.T, &e->B.X, &e->B.Y);
    mbedtls_mpi_free(&n); mbedtls_mpi_free(&x);
}

static void ed_end(ed_ctx *e)
{
    mbedtls_mpi_free(&e->d); mbedtls_mpi_free(&e->d2); mbedtls_mpi_free(&e->sqrtm1); mbedtls_mpi_free(&e->L);
    ge_free(&e->B); fe_end(&e->f);
}

/* r = a + b (r may alias a or b) */
static void ge_add(ed_ctx *e, ge *r, const ge *a, const ge *b)
{
    fe_ctx *c = &e->f; mbedtls_mpi A, B, C, D, t;
    mbedtls_mpi_init(&A); mbedtls_mpi_init(&B); mbedtls_mpi_init(&C); mbedtls_mpi_init(&D); mbedtls_mpi_init(&t);
    fsub(c, &A, &a->Y, &a->X); fsub(c, &t, &b->Y, &b->X); fmul(c, &A, &A, &t);
    fadd(c, &B, &a->Y, &a->X); fadd(c, &t, &b->Y, &b->X); fmul(c, &B, &B, &t);
    fmul(c, &C, &a->T, &e->d2); fmul(c, &C, &C, &b->T);
    fmul(c, &D, &a->Z, &b->Z); fadd(c, &D, &D, &D);
    /* E = B - A, F = D - C, G = D + C, H = B + A */
    fsub(c, &t, &B, &A);          /* E */
    fadd(c, &B, &B, &A);          /* H */
    fsub(c, &A, &D, &C);          /* F */
    fadd(c, &D, &D, &C);          /* G */
    fmul(c, &r->X, &t, &A);       /* E F */
    fmul(c, &r->Y, &D, &B);       /* G H */
    fmul(c, &r->T, &t, &B);       /* E H */
    fmul(c, &r->Z, &A, &D);       /* F G */
    mbedtls_mpi_free(&A); mbedtls_mpi_free(&B); mbedtls_mpi_free(&C); mbedtls_mpi_free(&D); mbedtls_mpi_free(&t);
}

/* r = k * a, k a little-endian 32-byte scalar */
static void ge_mul(ed_ctx *e, ge *r, const uint8_t k[32], const ge *a)
{
    ge q; int i;
    ge_init(&q); ge_copy(&e->f, &q, a); ge_zero(&e->f, r);
    for (i = 255; i >= 0; i--) {
        ge_add(e, r, r, r);
        if ((k[i >> 3] >> (i & 7)) & 1) ge_add(e, r, r, &q);
    }
    ge_free(&q);
}

static void ge_encode(ed_ctx *e, uint8_t out[32], const ge *a)
{
    fe_ctx *c = &e->f; mbedtls_mpi zi, x, y;
    mbedtls_mpi_init(&zi); mbedtls_mpi_init(&x); mbedtls_mpi_init(&y);
    finv(c, &zi, &a->Z); fmul(c, &x, &a->X, &zi); fmul(c, &y, &a->Y, &zi);
    FE(mbedtls_mpi_write_binary_le(&y, out, 32));
    out[31] |= (uint8_t)(mbedtls_mpi_get_bit(&x, 0) << 7);
    mbedtls_mpi_free(&zi); mbedtls_mpi_free(&x); mbedtls_mpi_free(&y);
}

/* RFC 8032 5.1.3; -1 when the encoding is not a curve point. */
static int ge_decode(ed_ctx *e, ge *r, const uint8_t in[32])
{
    fe_ctx *c = &e->f; uint8_t b[32]; int sign = in[31] >> 7, ok = -1;
    mbedtls_mpi u, v, v3, t, x, ex;
    mbedtls_mpi_init(&u); mbedtls_mpi_init(&v); mbedtls_mpi_init(&v3); mbedtls_mpi_init(&t);
    mbedtls_mpi_init(&x); mbedtls_mpi_init(&ex);
    memcpy(b, in, 32); b[31] &= 127;
    FE(mbedtls_mpi_read_binary_le(&r->Y, b, 32));
    if (mbedtls_mpi_cmp_mpi(&r->Y, &c->p) >= 0) goto done;
    fmul(c, &t, &r->Y, &r->Y);                                  /* y^2 */
    FE(mbedtls_mpi_lset(&x, 1));
    fsub(c, &u, &t, &x);                                        /* u = y^2 - 1 */
    fmul(c, &v, &t, &e->d); fadd(c, &v, &v, &x);                /* v = d y^2 + 1 */
    fmul(c, &v3, &v, &v); fmul(c, &v3, &v3, &v);                /* v^3 */
    fmul(c, &t, &v3, &v3); fmul(c, &t, &t, &v); fmul(c, &t, &t, &u);   /* u v^7 */
    FE(mbedtls_mpi_sub_int(&ex, &c->p, 5)); FE(mbedtls_mpi_shift_r(&ex, 3));
    FE(mbedtls_mpi_exp_mod(&t, &t, &ex, &c->p, NULL));          /* (u v^7)^((p-5)/8) */
    fmul(c, &x, &u, &v3); fmul(c, &x, &x, &t);                  /* candidate x */
    fmul(c, &t, &x, &x); fmul(c, &t, &t, &v);                   /* v x^2 */
    if (mbedtls_mpi_cmp_mpi(&t, &u) != 0) {
        fadd(c, &t, &t, &u);
        if (mbedtls_mpi_cmp_int(&t, 0) != 0) goto done;         /* neither u nor -u */
        fmul(c, &x, &x, &e->sqrtm1);
    }
    if (mbedtls_mpi_cmp_int(&x, 0) == 0 && sign) goto done;
    if ((int)mbedtls_mpi_get_bit(&x, 0) != sign) FE(mbedtls_mpi_sub_mpi(&x, &c->p, &x));
    FE(mbedtls_mpi_copy(&r->X, &x)); FE(mbedtls_mpi_lset(&r->Z, 1)); fmul(c, &r->T, &r->X, &r->Y);
    ok = c->err ? -1 : 0;
done:
    mbedtls_mpi_free(&u); mbedtls_mpi_free(&v); mbedtls_mpi_free(&v3); mbedtls_mpi_free(&t);
    mbedtls_mpi_free(&x); mbedtls_mpi_free(&ex);
    return ok;
}

/* out = (64-byte little-endian h) mod L, 32 bytes little-endian */
static void sc_reduce(ed_ctx *e, uint8_t out[32], const uint8_t h[64])
{
    fe_ctx *c = &e->f; mbedtls_mpi x;
    mbedtls_mpi_init(&x);
    FE(mbedtls_mpi_read_binary_le(&x, h, 64)); FE(mbedtls_mpi_mod_mpi(&x, &x, &e->L));
    FE(mbedtls_mpi_write_binary_le(&x, out, 32));
    mbedtls_mpi_free(&x);
}

static void sha512_3(const uint8_t *a, size_t an, const uint8_t *b, size_t bn, const uint8_t *m, size_t mn, uint8_t out[64])
{
    mbedtls_sha512_context s;
    mbedtls_sha512_init(&s); mbedtls_sha512_starts(&s, 0);
    if (an) mbedtls_sha512_update(&s, a, an);
    if (bn) mbedtls_sha512_update(&s, b, bn);
    if (mn) mbedtls_sha512_update(&s, m, mn);
    mbedtls_sha512_finish(&s, out); mbedtls_sha512_free(&s);
}

/* a = clamped scalar, prefix = second half of SHA-512(seed), pk = [a]B */
static void ed_expand(ed_ctx *e, const uint8_t seed[32], uint8_t a[32], uint8_t prefix[32], uint8_t pk[32])
{
    uint8_t h[64]; ge A;
    mbedtls_sha512(seed, 32, h, 0);
    memcpy(a, h, 32); a[0] &= 248; a[31] &= 127; a[31] |= 64;
    memcpy(prefix, h + 32, 32);
    ge_init(&A); ge_mul(e, &A, a, &e->B); ge_encode(e, pk, &A); ge_free(&A);
    hc_wipe(h, sizeof h);
}

int hc_ed25519_public(uint8_t pk[32], const uint8_t seed[32])
{
    ed_ctx e; uint8_t a[32], prefix[32]; int err;
    ed_begin(&e); ed_expand(&e, seed, a, prefix, pk);
    err = e.f.err; ed_end(&e);
    hc_wipe(a, sizeof a); hc_wipe(prefix, sizeof prefix);
    return err ? -1 : 0;
}

int hc_ed25519_sign(uint8_t sig[64], const uint8_t *m, size_t n, const uint8_t seed[32])
{
    ed_ctx e; fe_ctx *c; uint8_t a[32], prefix[32], pk[32], h[64], r[32], k[32]; ge R; int err;
    mbedtls_mpi S, K, A;
    ed_begin(&e); c = &e.f;
    ed_expand(&e, seed, a, prefix, pk);
    sha512_3(prefix, 32, NULL, 0, m, n, h); sc_reduce(&e, r, h);
    ge_init(&R); ge_mul(&e, &R, r, &e.B); ge_encode(&e, sig, &R); ge_free(&R);
    sha512_3(sig, 32, pk, 32, m, n, h); sc_reduce(&e, k, h);
    mbedtls_mpi_init(&S); mbedtls_mpi_init(&K); mbedtls_mpi_init(&A);
    FE(mbedtls_mpi_read_binary_le(&S, r, 32)); FE(mbedtls_mpi_read_binary_le(&K, k, 32));
    FE(mbedtls_mpi_read_binary_le(&A, a, 32));
    FE(mbedtls_mpi_mul_mpi(&K, &K, &A)); FE(mbedtls_mpi_add_mpi(&S, &S, &K)); FE(mbedtls_mpi_mod_mpi(&S, &S, &e.L));
    FE(mbedtls_mpi_write_binary_le(&S, sig + 32, 32));
    mbedtls_mpi_free(&S); mbedtls_mpi_free(&K); mbedtls_mpi_free(&A);
    err = c->err; ed_end(&e);
    hc_wipe(a, sizeof a); hc_wipe(prefix, sizeof prefix); hc_wipe(r, sizeof r); hc_wipe(h, sizeof h);
    return err ? -1 : 0;
}

int hc_ed25519_verify(const uint8_t sig[64], const uint8_t *m, size_t n, const uint8_t pk[32])
{
    ed_ctx e; fe_ctx *c; ge A, R, sB, kA; uint8_t h[64], k[32], x[32], y[32]; int ok = 0;
    mbedtls_mpi S;
    ed_begin(&e); c = &e.f;
    ge_init(&A); ge_init(&R); ge_init(&sB); ge_init(&kA); mbedtls_mpi_init(&S);
    FE(mbedtls_mpi_read_binary_le(&S, sig + 32, 32));
    if (c->err || mbedtls_mpi_cmp_mpi(&S, &e.L) >= 0) goto done;     /* S must be reduced */
    if (ge_decode(&e, &A, pk) || ge_decode(&e, &R, sig)) goto done;
    sha512_3(sig, 32, pk, 32, m, n, h); sc_reduce(&e, k, h);
    ge_mul(&e, &sB, sig + 32, &e.B);
    ge_mul(&e, &kA, k, &A); ge_add(&e, &kA, &kA, &R);
    ge_encode(&e, x, &sB); ge_encode(&e, y, &kA);
    ok = !c->err && memcmp(x, y, 32) == 0;
done:
    ge_free(&A); ge_free(&R); ge_free(&sB); ge_free(&kA); mbedtls_mpi_free(&S);
    ed_end(&e);
    return ok;
}
