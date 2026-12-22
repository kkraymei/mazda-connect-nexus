/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * HiChain (OpenHarmony deviceauth_lite) in the car's role: the messages the
 * phone's HiCar sends over the business-19 auth connection, inside the
 * oper_type 3 envelope. Pure logic, no I/O; random bytes come from a callback
 * so tests can inject the sequence the published vectors were made with.
 *
 *   first pairing (operationCode 1, BIND, needs the 6-digit PIN):
 *     phone 0x0001 PAKE request      -> car 0x8001 challenge, salt, epk
 *     phone 0x0002 confirm (kcf)     -> car 0x8002 kcf
 *     phone 0x0003 exAuthInfo        -> car 0x8003 exAuthInfo, then success
 *   PAKE: SPEKE over the RFC 3526 3072-bit group; base = HKDF(PIN, salt,
 *   "hichain_speke_base_info")^2, shared = epk^esk, HKDF(shared, salt,
 *   "hichain_speke_sessionkey_info", 32) = 16-byte key || 16-byte HMAC key,
 *   kcf = HMAC(sender's challenge || receiver's challenge), output key =
 *   HKDF(key, salt, "hichain_return_key", 16). The exchange swaps Ed25519
 *   long-term keys under AES-GCM with that key; the car then trusts the phone.
 *   reconnect (operationCode 2, AUTHENTICATE, phone already trusted):
 *     phone 0x0011 challenge, X25519 epk -> car 0x8011 authData (signature)
 *     phone 0x0012 authData              -> car 0x8012 authReturn, then success
 *   Errors are answered with 0x8080 {"errorCode":N}; a 0x8080 from the phone
 *   ends the session without an answer.
 *
 * Protocol facts are from OpenHarmony security_deviceauth (deviceauth_lite,
 * Apache-2.0) and the car-role description in GGBondLab/OpenHC core:auth; the
 * code is written from those facts. Output strings match the original library
 * byte for byte (tested against vectors/accessory-vectors.json).
 */
#ifndef HICAR_HICHAIN_H
#define HICAR_HICHAIN_H
#include <stddef.h>
#include <stdint.h>

#define HC_MAX_PEERS 4
#define HC_KEY_LEN 16
#define HC_MAX_ID 64

/* HcResult values reported per message */
enum { HC_END_SUCCESS = 0, HC_END_FAILED = 1, HC_KEY_AGREEMENT_PROCESSING = 2, HC_KEY_AGREEMENT_END = 3 };

/* The car's long-term identity and the phones it trusts. */
typedef struct { uint8_t id[HC_MAX_ID]; size_t idlen; uint8_t pk[32]; } hc_peer;
typedef struct { int have_seed; uint8_t seed[32]; int npeers; hc_peer peers[HC_MAX_PEERS]; } hc_trust;

/* Text form for a file: "seed <hex>\n" then "peer <id hex> <pk hex>\n" lines. */
int hc_trust_parse(const char *text, size_t n, hc_trust *t);          /* 0 = ok (empty text = empty store) */
size_t hc_trust_format(const hc_trust *t, char *out, size_t cap);     /* length, 0 = does not fit */
int hc_trust_find(const hc_trust *t, const uint8_t *id, size_t idlen); /* index or -1 */

typedef int (*hc_rand_fn)(void *ctx, uint8_t *out, size_t n);         /* 0 = ok */

typedef struct {
    int state, last;            /* protocol state of one sub-protocol (PAKE or STS) */
} hc_proto;

typedef struct {
    /* configuration */
    uint8_t self_id[HC_MAX_ID]; size_t self_len;
    uint8_t peer_id[HC_MAX_ID]; size_t peer_len;
    char pin[7]; int have_pin;
    hc_trust *trust;
    hc_rand_fn rnd; void *rctx;
    /* local identity (from the store, or new until the pairing commits it) */
    uint8_t seed[32], pk[32];
    int peer_trusted;
    /* session */
    int state, last, op, finished, have_pake, pake_client, have_sts;
    hc_proto pake, sts;
    uint8_t salt[16], chal[16], peer_chal[16]; size_t peer_chal_len;
    uint8_t esk[32], pake_key[16], hmac_key[32];
    uint8_t x_priv[32], x_pub[32], peer_epk[32], sts_key[16];
    uint8_t out_key[HC_KEY_LEN]; int have_out_key;
    char *cache_start, *cache_end;  /* STS answers, re-sent on a retransmitted request */
    int trust_changed;          /* the store was updated: persist it */
} hc_server;

/* What one phone message produced. */
typedef struct {
    char reply[2048]; size_t reply_len;   /* reply_len 0 = nothing to send */
    int result;          /* HcResult, -1 = none */
    int local_error;     /* our error code (also sent as 0x8080), 0 = none */
    int peer_error;      /* errorCode of the phone's 0x8080, -1 = none */
    int input_error;     /* message unreadable: session over, nothing sent, no result */
    int message;         /* the phone's message code, -1 if unknown */
    uint8_t key[HC_KEY_LEN]; int have_key;   /* on HC_END_SUCCESS */
} hc_out;

/* self/peer: the car's and the phone's auth ids (ASCII, 1..64 bytes). pin: 6 digits or
 * NULL (reconnect only). Draws 32 bytes for a new long-term key when the store has none.
 * 0 = ok. */
int hc_server_init(hc_server *s, const char *self, const char *peer, const char *pin,
                   hc_trust *trust, hc_rand_fn rnd, void *rctx);
void hc_server_message(hc_server *s, const char *msg, size_t n, hc_out *o);
int hc_server_finished(const hc_server *s);
void hc_server_free(hc_server *s);   /* wipes the secrets */
#endif
