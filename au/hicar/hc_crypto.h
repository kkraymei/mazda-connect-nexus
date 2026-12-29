/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The primitives HiChain pairing needs, over the mbedtls subset in mbedtls/:
 * SHA-256/512, HMAC-SHA256, HKDF-SHA256, AES-GCM (16-byte tag), modular
 * exponentiation in the RFC 3526 3072-bit MODP group, and X25519 / Ed25519
 * (RFC 7748 / RFC 8032; mbedtls 3.6 has no Ed25519, so both curves are done
 * here on mbedtls_mpi field arithmetic).
 *
 * The 25519 code is not constant-time: it runs on the car against one phone on
 * a USB cable, where timing side channels are not a concern. All functions
 * return 0 on success and -1 on failure unless noted.
 */
#ifndef HICAR_HC_CRYPTO_H
#define HICAR_HC_CRYPTO_H
#include <stddef.h>
#include <stdint.h>

#define HC_MODP_LEN 384

void hc_sha256(const uint8_t *p, size_t n, uint8_t out[32]);
int hc_hmac_sha256(const uint8_t *key, size_t kn, const uint8_t *msg, size_t n, uint8_t out[32]);
int hc_hkdf_sha256(const uint8_t *ikm, size_t ikmn, const uint8_t *salt, size_t saltn,
                   const uint8_t *info, size_t infon, uint8_t *out, size_t outn);
/* out = ciphertext || 16-byte tag (n + 16 bytes). */
int hc_gcm_encrypt(const uint8_t *key, size_t keyn, const uint8_t *nonce, size_t noncen,
                   const uint8_t *aad, size_t aadn, const uint8_t *plain, size_t n, uint8_t *out);
/* in = ciphertext || tag (n >= 16); out gets n - 16 bytes. -1 also when the tag is wrong. */
int hc_gcm_decrypt(const uint8_t *key, size_t keyn, const uint8_t *nonce, size_t noncen,
                   const uint8_t *aad, size_t aadn, const uint8_t *in, size_t n, uint8_t *out);

/* AES-128-CTR as DMSDP uses it: the 16-byte IV is the initial counter, incremented as one
 * 128-bit big-endian number (wrapping); out = in XOR keystream (in and out may be the same). */
int hc_aes_ctr(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out);

/* out = base^exp mod p3072, 384 bytes big-endian (both inputs unsigned big-endian). */
int hc_modp_pow(const uint8_t *base, size_t bn, const uint8_t *exp, size_t en, uint8_t out[HC_MODP_LEN]);
/* 1 when 1 < v < p - 1 (and v is at most 384 bytes), else 0. */
int hc_modp_valid(const uint8_t *v, size_t n);

/* X25519: out = scalar * point; -1 when the result is all zero (small-order point). */
int hc_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
int hc_x25519_base(uint8_t out[32], const uint8_t scalar[32]);

int hc_ed25519_public(uint8_t pk[32], const uint8_t seed[32]);
int hc_ed25519_sign(uint8_t sig[64], const uint8_t *m, size_t n, const uint8_t seed[32]);
/* 1 = valid, 0 = invalid or malformed. */
int hc_ed25519_verify(const uint8_t sig[64], const uint8_t *m, size_t n, const uint8_t pk[32]);

/* Overwrite secrets in a way the compiler keeps. */
void hc_wipe(void *p, size_t n);
#endif
