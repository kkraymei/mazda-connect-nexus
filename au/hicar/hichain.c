/* SPDX-License-Identifier: AGPL-3.0-or-later
 * See hichain.h. State handling follows deviceauth_lite (hichain.c distribution,
 * pake_server.c, sts_server.c, exchange_auth_info.c). */
#include "hichain.h"
#include "hc_crypto.h"
#include "hc_json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* HcError codes used here */
enum {
    E_INPUT = 1, E_INNER = 2, E_STATE = 3, E_SERVICE_CONFIRM = 4, E_UNKNOWN_MESSAGE = 5,
    E_REPEATED_REFERENCE = 7, E_BUILD_OBJECT = 9, E_VERSION = 12, E_VERIFY_PROOF = 17,
    E_SESSION_KEY = 19, E_STS_SHARED = 21, E_PAKE_OBJECT = 24, E_DECRYPT = 26, E_SIGN_SHORT = 28,
    E_VERIFY_EXCHANGE = 29, E_SAVE_LTPK = 31, E_RANDOM = 36, E_INCONSISTENT = 38, E_OPCODE = 39,
    E_MEMCPY = 40, E_PROTOCOL_STATE = 41,
};
/* message codes */
enum {
    M_PAKE_REQ = 0x0001, M_PAKE_CONFIRM = 0x0002, M_EXCHANGE_REQ = 0x0003,
    M_STS_START = 0x0011, M_STS_ACK = 0x0012,
    M_ADD_REQ = 0x0023, M_REMOVE_REQ = 0x0033, M_CLONE_START = 0x0041, M_CLONE_ACK = 0x0042,
    M_PAKE_RSP = 0x8001, M_PAKE_CONFIRM_RSP = 0x8002, M_EXCHANGE_RSP = 0x8003,
    M_STS_START_RSP = 0x8011, M_STS_ACK_RSP = 0x8012,
    M_ADD_RSP = 0x8023, M_REMOVE_RSP = 0x8033, M_CLONE_START_RSP = 0x8041, M_CLONE_ACK_RSP = 0x8042,
    M_INFORM = 0x8080,
};
/* operation codes */
enum { OP_NONE = 0, OP_BIND = 1, OP_AUTHENTICATE = 2, OP_ADD = 3, OP_REMOVE = 4, OP_UNBIND = 5,
       OP_AUTH_KEY_AGREEMENT = 6, OP_SEC_CLONE = 8, OP_INVALID = -1 };
/* session states / sub-protocol states */
enum { S_INIT, S_KEY_AGREEMENT, S_OPERATION, S_OVER };
enum { P_UNINIT, P_INIT, P_START_REQUEST, P_START_RESPONSE, P_END_REQUEST, P_TIMEOUT, P_ERROR, P_FINISH };
enum { MOD_PAKE, MOD_STS, MOD_EXCHANGE, MOD_OTHER };

#define VERSION_FIELDS "\"version\":{\"currentVersion\":\"1.0.0\",\"minVersion\":\"1.0.0\"}"
#define CH 16

/* ---- trust store text ---------------------------------------------------------------- */
static void hexup(const uint8_t *p, size_t n, char *out)
{
    static const char h[] = "0123456789ABCDEF";
    size_t i;
    for (i = 0; i < n; i++) { out[2 * i] = h[p[i] >> 4]; out[2 * i + 1] = h[p[i] & 15]; }
    out[2 * n] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* ASCII hex of at most max bytes; -1 = odd length, non-hex or too long */
static long unhex(const char *s, size_t n, uint8_t *out, size_t max)
{
    size_t i;
    if (n % 2 || n / 2 > max) return -1;
    for (i = 0; i < n / 2; i++) {
        int a = hexval(s[2 * i]), b = hexval(s[2 * i + 1]);
        if (a < 0 || b < 0) return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return (long)(n / 2);
}

int hc_trust_parse(const char *text, size_t n, hc_trust *t)
{
    const char *p = text, *end = text + n;
    memset(t, 0, sizeof *t);
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p)), *e = nl ? nl : end;
        char line[400]; size_t k = (size_t)(e - p);
        if (k >= sizeof line) return -1;
        memcpy(line, p, k); line[k] = 0;
        if (k && line[k - 1] == '\r') line[--k] = 0;
        p = nl ? nl + 1 : end;
        if (!k || line[0] == '#') continue;
        if (!strncmp(line, "seed ", 5)) {
            if (unhex(line + 5, strlen(line + 5), t->seed, 32) != 32) return -1;
            t->have_seed = 1;
        } else if (!strncmp(line, "peer ", 5)) {
            char *sp = strchr(line + 5, ' '); hc_peer *pe; long il;
            if (!sp || t->npeers >= HC_MAX_PEERS) return -1;
            pe = &t->peers[t->npeers];
            il = unhex(line + 5, (size_t)(sp - line - 5), pe->id, HC_MAX_ID);
            if (il < 1 || unhex(sp + 1, strlen(sp + 1), pe->pk, 32) != 32) return -1;
            pe->idlen = (size_t)il;
            t->npeers++;
        } else return -1;
    }
    return 0;
}

size_t hc_trust_format(const hc_trust *t, char *out, size_t cap)
{
    size_t o = 0; int i; char h[2 * HC_MAX_ID + 1], k[65];
    if (cap < 1) return 0;
    out[0] = 0;
    if (t->have_seed) {
        hexup(t->seed, 32, k);
        o += (size_t)snprintf(out + o, cap - o, "seed %s\n", k);
        hc_wipe(k, sizeof k);
        if (o >= cap) return 0;
    }
    for (i = 0; i < t->npeers; i++) {
        hexup(t->peers[i].id, t->peers[i].idlen, h); hexup(t->peers[i].pk, 32, k);
        o += (size_t)snprintf(out + o, cap - o, "peer %s %s\n", h, k);
        if (o >= cap) return 0;
    }
    return o;
}

int hc_trust_find(const hc_trust *t, const uint8_t *id, size_t idlen)
{
    int i;
    for (i = 0; i < t->npeers; i++)
        if (t->peers[i].idlen == idlen && !memcmp(t->peers[i].id, id, idlen)) return i;
    return -1;
}

/* ---- helpers -------------------------------------------------------------------------- */
typedef struct { int code; } fail;   /* error carried out of the handlers */

static int draw(hc_server *s, uint8_t *p, size_t n) { return s->rnd(s->rctx, p, n); }

static void pset(hc_proto *p, int next)
{
    if (p->state == P_TIMEOUT || p->state == P_ERROR || p->state == P_FINISH) return;
    if (next < p->state) return;
    if (p->state != next) { p->last = p->state; p->state = next; }
}
static int can_start(const hc_proto *p) { return p->state == P_INIT || p->last == P_INIT; }
static int can_end(const hc_proto *p) { return p->state == P_START_RESPONSE || p->last == P_START_RESPONSE; }

static void sset(hc_server *s, int next) { if (s->state != next) { s->last = s->state; s->state = next; } }

/* version "a.b.c": dot-separated (empty parts skipped), each the leading decimal number (sign
 * and leading blanks allowed, wraps to 32 bits, saturates past 64 bits), missing parts 0. */
static void parse_version(const char *t, unsigned long v[3])
{
    int part = 0;
    v[0] = v[1] = v[2] = 0;
    while (*t && part < 3) {
        const char *e = strchr(t, '.');
        size_t n = e ? (size_t)(e - t) : strlen(t);
        if (n) {
            const char *q = t, *qe = t + n; int neg = 0, digits = 0, sat = 0; unsigned long long x = 0;
            while (q < qe && (*q == ' ' || (*q >= '\t' && *q <= '\r'))) q++;
            if (q < qe && (*q == '+' || *q == '-')) { neg = *q == '-'; q++; }
            while (q < qe && *q >= '0' && *q <= '9') {
                unsigned d = (unsigned)(*q - '0');
                if (x > (~0ULL - d) / 10) sat = 1; else x = x * 10 + d;
                q++; digits++;
            }
            if (sat) x = ~0ULL;
            else if (neg) x = (unsigned long long)(-(long long)x);
            v[part++] = digits ? (unsigned long)(x & 0xffffffffULL) : 0;
        }
        t += n + (e ? 1 : 0);
        if (!e) break;
    }
}

static int vcmp(const unsigned long a[3])
{
    static const unsigned long cur[3] = { 1, 0, 0 };
    int i;
    for (i = 0; i < 3; i++) if (a[i] != cur[i]) return a[i] < cur[i] ? -1 : 1;
    return 0;
}

static const hj *field(const hj *o, const char *k) { return hj_get(o, k); }
static int int_field(const hj *o, const char *k, int *v) { return hj_int(field(o, k), v); }

/* required hex string field of at most max bytes; returns length or -1 */
static long hex_field(const hj *o, const char *k, uint8_t *out, size_t max)
{
    const hj *v = field(o, k);
    if (!v || v->t != HJ_STR) return -1;
    return unhex(v->s, v->slen, out, max);
}

static int version_ok(const hj *payload, int *supported)
{
    const hj *v = field(payload, "version"), *c, *m;
    unsigned long cv[3], mv[3];
    if (!v || v->t != HJ_OBJ) return -1;
    c = field(v, "currentVersion"); m = field(v, "minVersion");
    if (!c || c->t != HJ_STR || !m || m->t != HJ_STR) return -1;
    parse_version(c->s, cv); parse_version(m->s, mv);
    *supported = vcmp(cv) >= 0 && vcmp(mv) <= 0;
    return 0;
}

static void pad16(const uint8_t *p, size_t n, uint8_t out[CH]) { memset(out, 0, CH); memcpy(out, p, n > CH ? CH : n); }

/* nonce(12) || GCM(plain) */
static int seal(hc_server *s, const uint8_t *key, const uint8_t *plain, size_t n, const uint8_t *aad, size_t an,
                uint8_t *out, size_t *outn)
{
    if (draw(s, out, 12)) return -1;
    if (hc_gcm_encrypt(key, 16, out, 12, aad, an, plain, n, out + 12)) return -1;
    *outn = 12 + n + 16;
    return 0;
}

static long open_(const uint8_t *key, const uint8_t *in, size_t n, const uint8_t *aad, size_t an, uint8_t *out, size_t maxplain)
{
    if (n < 12 || n - 12 <= 16 || n - 12 - 16 > maxplain) return -1;
    if (hc_gcm_decrypt(key, 16, in, 12, aad, an, in + 12, n - 12, out)) return -1;
    return (long)(n - 12 - 16);
}

static void reply_inform(hc_out *o, int code)
{
    o->reply_len = (size_t)snprintf(o->reply, sizeof o->reply, "{\"message\":%d, \"payload\":{\"errorCode\":%d}}",
                                    M_INFORM, code & 0xffff);
}

/* ---- PAKE ------------------------------------------------------------------------------- */
static int pake_start(hc_server *s, const hj *payload, hc_out *o)
{
    uint8_t secret[32], gen[HC_MODP_LEN], epk[HC_MODP_LEN], two = 2;
    char hc[33], hs[33], he[2 * HC_MODP_LEN + 1];
    int supported = 0;
    if (!can_start(&s->pake)) return E_PROTOCOL_STATE;
    version_ok(payload, &supported);
    if (!supported) { pset(&s->pake, P_ERROR); return E_VERSION; }
    if (s->pake.state == P_INIT) {
        if (draw(s, s->salt, 16) || draw(s, s->chal, 16) || draw(s, s->esk, 32)) return E_RANDOM;
    }
    if (hc_hkdf_sha256((const uint8_t *)s->pin, s->have_pin ? 6 : 0, s->salt, 16,
                       (const uint8_t *)"hichain_speke_base_info", 23, secret, 32) ||
        hc_modp_pow(secret, 32, &two, 1, gen) || hc_modp_pow(gen, HC_MODP_LEN, s->esk, 32, epk)) {
        hc_wipe(secret, sizeof secret);
        return E_INNER;
    }
    hc_wipe(secret, sizeof secret);
    hexup(s->chal, 16, hc); hexup(s->salt, 16, hs); hexup(epk, HC_MODP_LEN, he);
    o->reply_len = (size_t)snprintf(o->reply, sizeof o->reply,
        "{\"message\":%d,\"payload\":{" VERSION_FIELDS ",\"challenge\":\"%s\",\"salt\":\"%s\",\"epk\":\"%s\"}}",
        M_PAKE_RSP, hc, hs, he);
    pset(&s->pake, P_START_RESPONSE);
    return 0;
}

static int pake_end(hc_server *s, const uint8_t *chal, size_t cn, const uint8_t *epk, size_t en,
                    const uint8_t *kcf, size_t kn, hc_out *o)
{
    uint8_t shared[HC_MODP_LEN], okm[32], m[2 * CH], mac[32], a[CH], b[CH];
    char hk[65]; int bad;
    if (!can_end(&s->pake)) return E_PROTOCOL_STATE;
    memcpy(s->peer_chal, chal, cn); s->peer_chal_len = cn;
    if (!hc_modp_valid(epk, en)) { pset(&s->pake, P_ERROR); return E_SESSION_KEY; }
    if (hc_modp_pow(epk, en, s->esk, 32, shared) ||
        hc_hkdf_sha256(shared, HC_MODP_LEN, s->salt, 16, (const uint8_t *)"hichain_speke_sessionkey_info", 29, okm, 32)) {
        hc_wipe(shared, sizeof shared);
        return E_INNER;
    }
    hc_wipe(shared, sizeof shared);
    memcpy(s->pake_key, okm, 16);
    memset(s->hmac_key, 0, 32); memcpy(s->hmac_key, okm + 16, 16);
    hc_wipe(okm, sizeof okm);
    pad16(s->peer_chal, s->peer_chal_len, a); pad16(s->chal, 16, b);
    memcpy(m, a, CH); memcpy(m + CH, b, CH);
    hc_hmac_sha256(s->hmac_key, 32, m, sizeof m, mac);
    bad = kn != 32 || memcmp(mac, kcf, 32) != 0;
    if (bad) { pset(&s->pake, P_ERROR); return E_VERIFY_PROOF; }
    if (hc_hkdf_sha256(s->pake_key, 16, s->salt, 16, (const uint8_t *)"hichain_return_key", 18, s->out_key, HC_KEY_LEN))
        return E_INNER;
    s->have_out_key = 1;
    memcpy(m, b, CH); memcpy(m + CH, a, CH);
    hc_hmac_sha256(s->hmac_key, 32, m, sizeof m, mac);
    hexup(mac, 32, hk);
    o->reply_len = (size_t)snprintf(o->reply, sizeof o->reply, "{\"message\":%d,\"payload\":{\"kcfData\":\"%s\"}}",
                                    M_PAKE_CONFIRM_RSP, hk);
    pset(&s->pake, P_FINISH);
    return 0;
}

/* ---- long-term key exchange (after PAKE) ---------------------------------------------- */
static int exchange(hc_server *s, const uint8_t *cipher, size_t cn, hc_out *o)
{
    uint8_t plain[300], src[2 * CH + 300], dig[32], sig[64], a[CH], b[CH], out[12 + 300 + 16];
    uint8_t pid[HC_MAX_ID], ppk[HC_MAX_ID];
    char info[2 * HC_MAX_ID + 2 * 32 + 40], hex[2 * sizeof out + 1], hid[2 * HC_MAX_ID + 1], hpk[65];
    long pn, il = -1, kl = -1; size_t infolen, on, nul, st;
    hj *j = NULL;
    if (!s->have_pake) return E_PAKE_OBJECT;
    pn = open_(s->pake_key, cipher, cn, (const uint8_t *)"hichain_exchange_request", 24, plain, sizeof plain);
    if (pn < 0) return E_DECRYPT;
    if (pn <= 64) return E_SIGN_SHORT;
    infolen = (size_t)pn - 64;
    memcpy(sig, plain + infolen, 64);
    /* the auth info: up to the first NUL, leading blanks/controls skipped, first JSON object */
    for (nul = 0; nul < infolen && plain[nul]; nul++) continue;
    for (st = 0; st < nul && plain[st] <= 0x20; st++) continue;
    {
        long end = hj_object_end((const char *)plain + st, nul - st);
        if (end > 0) j = hj_parse((const char *)plain + st, (size_t)end);
    }
    if (j && j->t == HJ_OBJ) {
        il = hex_field(j, "authId", pid, HC_MAX_ID);
        kl = hex_field(j, "authPk", ppk, HC_MAX_ID);
    }
    hj_free(j);
    if (il < 0 || kl < 0) return E_DECRYPT;
    pad16(s->peer_chal, s->peer_chal_len, a); pad16(s->chal, 16, b);
    memcpy(src, a, CH); memcpy(src + CH, b, CH); memcpy(src + 2 * CH, plain, infolen);
    hc_sha256(src, 2 * CH + infolen, dig);
    if (kl != 32 || !hc_ed25519_verify(sig, dig, 32, ppk)) return E_VERIFY_EXCHANGE;

    hexup(s->self_id, s->self_len, hid); hexup(s->pk, 32, hpk);
    infolen = (size_t)snprintf(info, sizeof info, "{\"authId\":\"%s\", \"authPk\":\"%s\"}", hid, hpk);
    memcpy(src, b, CH); memcpy(src + CH, a, CH); memcpy(src + 2 * CH, info, infolen);
    hc_sha256(src, 2 * CH + infolen, dig);
    if (hc_ed25519_sign(sig, dig, 32, s->seed)) return E_INNER;
    memcpy(plain, info, infolen); memcpy(plain + infolen, sig, 64);
    if (seal(s, s->pake_key, plain, infolen + 64, (const uint8_t *)"hichain_exchange_response", 25, out, &on)) return E_INNER;
    if (il < 1 || il > HC_MAX_ID) return E_SAVE_LTPK;
    /* commit: our identity and the phone's key */
    {
        hc_trust *t = s->trust; int k = hc_trust_find(t, pid, (size_t)il);
        memcpy(t->seed, s->seed, 32); t->have_seed = 1;
        if (k < 0) {
            if (t->npeers == HC_MAX_PEERS) { memmove(&t->peers[0], &t->peers[1], sizeof t->peers[0] * (HC_MAX_PEERS - 1)); t->npeers--; }
            k = t->npeers++;
        }
        memcpy(t->peers[k].id, pid, (size_t)il); t->peers[k].idlen = (size_t)il; memcpy(t->peers[k].pk, ppk, 32);
        s->trust_changed = 1;
    }
    hexup(out, on, hex);
    o->reply_len = (size_t)snprintf(o->reply, sizeof o->reply, "{\"message\":%d,\"payload\":{\"exAuthInfo\":\"%s\"}}",
                                    M_EXCHANGE_RSP, hex);
    return 0;
}

/* ---- STS (trusted reconnect) ------------------------------------------------------------ */
static char *dupn(const char *p, size_t n) { char *d = malloc(n + 1); if (d) { memcpy(d, p, n); d[n] = 0; } return d; }

static int cached(hc_out *o, const char *c)
{
    o->reply_len = strlen(c);
    memcpy(o->reply, c, o->reply_len + 1);
    return 0;
}

static int sts_start(hc_server *s, const uint8_t *chal, size_t cn, const uint8_t *epk, size_t en, const hj *payload, hc_out *o)
{
    uint8_t shared[32], m[32 + HC_MAX_ID + 32 + HC_MAX_ID], dig[32], sig[64], ad[12 + 64 + 16];
    char hd[2 * sizeof ad + 1], hc[33], he[65], hs[33], hid[2 * HC_MAX_ID + 1];
    size_t mn = 0, an; int supported = 0;
    if (s->cache_start) return cached(o, s->cache_start);
    if (!can_start(&s->sts)) return E_PROTOCOL_STATE;
    version_ok(payload, &supported);
    if (!supported) { pset(&s->sts, P_ERROR); return E_VERSION; }
    memcpy(s->peer_chal, chal, cn); s->peer_chal_len = cn;
    memset(s->peer_epk, 0, 32); memcpy(s->peer_epk, epk, en);
    if (s->sts.state == P_INIT) {
        if (draw(s, s->x_priv, 32) || hc_x25519_base(s->x_pub, s->x_priv) || draw(s, s->salt, 16)) return E_RANDOM;
    }
    if (en != 32 || hc_x25519(shared, s->x_priv, s->peer_epk)) { pset(&s->sts, P_ERROR); return E_STS_SHARED; }
    if (hc_hkdf_sha256(shared, 32, s->salt, 16, (const uint8_t *)"hichain_auth_info", 17, s->sts_key, 16)) {
        hc_wipe(shared, sizeof shared);
        return E_INNER;
    }
    hc_wipe(shared, sizeof shared);
    memcpy(m + mn, s->x_pub, 32); mn += 32;
    memcpy(m + mn, s->self_id, s->self_len); mn += s->self_len;
    memcpy(m + mn, s->peer_epk, 32); mn += 32;
    memcpy(m + mn, s->peer_id, s->peer_len); mn += s->peer_len;
    hc_sha256(m, mn, dig);
    if (hc_ed25519_sign(sig, dig, 32, s->seed)) return E_INNER;
    if (seal(s, s->sts_key, sig, 64, s->peer_chal, s->peer_chal_len, ad, &an)) return E_INNER;
    if (s->sts.state == P_INIT && draw(s, s->chal, 16)) return E_RANDOM;
    hexup(ad, an, hd); hexup(s->chal, 16, hc); hexup(s->x_pub, 32, he); hexup(s->salt, 16, hs);
    hexup(s->self_id, s->self_len, hid);
    o->reply_len = (size_t)snprintf(o->reply, sizeof o->reply,
        "{\"authForm\":0,\"message\":%d,\"payload\":{\"authData\":\"%s\",\"challenge\":\"%s\",\"epk\":\"%s\","
        "\"salt\":\"%s\"," VERSION_FIELDS ",\"peerAuthId\":\"%s\",\"peerUserType\":\"0\"}}",
        M_STS_START_RSP, hd, hc, he, hs, hid);
    pset(&s->sts, P_START_RESPONSE);
    s->cache_start = dupn(o->reply, o->reply_len);
    return 0;
}

static int sts_end(hc_server *s, const uint8_t *ad, size_t an, hc_out *o)
{
    uint8_t sig[256], m[32 + HC_MAX_ID + 32 + HC_MAX_ID], dig[32], zero = 0, ret[12 + 1 + 16];
    char hr[2 * sizeof ret + 1];
    size_t mn = 0, rn; long sn; int k;
    if (s->cache_end) return cached(o, s->cache_end);
    if (!can_end(&s->sts)) return E_PROTOCOL_STATE;
    sn = open_(s->sts_key, ad, an, s->chal, 16, sig, sizeof sig);
    if (sn < 0) { pset(&s->sts, P_ERROR); return E_DECRYPT; }
    if (sn > 64) { pset(&s->sts, P_ERROR); return E_MEMCPY; }
    memcpy(m + mn, s->peer_epk, 32); mn += 32;
    memcpy(m + mn, s->peer_id, s->peer_len); mn += s->peer_len;
    memcpy(m + mn, s->x_pub, 32); mn += 32;
    memcpy(m + mn, s->self_id, s->self_len); mn += s->self_len;
    hc_sha256(m, mn, dig);
    k = hc_trust_find(s->trust, s->peer_id, s->peer_len);
    if (k < 0 || sn != 64 || !hc_ed25519_verify(sig, dig, 32, s->trust->peers[k].pk)) { pset(&s->sts, P_ERROR); return E_VERIFY_PROOF; }
    if (seal(s, s->sts_key, &zero, 1, s->peer_chal, s->peer_chal_len, ret, &rn)) return E_INNER;
    if (hc_hkdf_sha256(s->sts_key, 16, s->salt, 16, (const uint8_t *)"hichain_return_key", 18, s->out_key, HC_KEY_LEN))
        return E_INNER;
    s->have_out_key = 1;
    hexup(ret, rn, hr);
    o->reply_len = (size_t)snprintf(o->reply, sizeof o->reply,
        "{\"authForm\":0,\"message\":%d,\"payload\":{\"authReturn\":\"%s\"}}", M_STS_ACK_RSP, hr);
    pset(&s->sts, P_FINISH);
    s->cache_end = dupn(o->reply, o->reply_len);
    return 0;
}

/* ---- dispatch ----------------------------------------------------------------------------- */
int hc_server_init(hc_server *s, const char *self, const char *peer, const char *pin,
                   hc_trust *trust, hc_rand_fn rnd, void *rctx)
{
    size_t sl = strlen(self), pl = strlen(peer);
    memset(s, 0, sizeof *s);
    if (!sl || sl > HC_MAX_ID || !pl || pl > HC_MAX_ID) return -1;
    if (pin && (strlen(pin) != 6 || strspn(pin, "0123456789") != 6)) return -1;
    memcpy(s->self_id, self, sl); s->self_len = sl;
    memcpy(s->peer_id, peer, pl); s->peer_len = pl;
    if (pin) { memcpy(s->pin, pin, 7); s->have_pin = 1; }
    s->trust = trust; s->rnd = rnd; s->rctx = rctx;
    if (trust->have_seed) memcpy(s->seed, trust->seed, 32);
    else if (rnd(rctx, s->seed, 32)) return -1;
    if (hc_ed25519_public(s->pk, s->seed)) return -1;
    s->peer_trusted = hc_trust_find(trust, s->peer_id, s->peer_len) >= 0;
    s->pake.state = s->pake.last = P_INIT;
    s->sts.state = s->sts.last = P_INIT;
    return 0;
}

int hc_server_finished(const hc_server *s) { return s->finished; }

void hc_server_free(hc_server *s)
{
    free(s->cache_start); free(s->cache_end);
    hc_wipe(s, sizeof *s);
}

static void finish(hc_server *s)
{
    s->finished = 1;
    hc_wipe(s->esk, sizeof s->esk); hc_wipe(s->hmac_key, sizeof s->hmac_key);
    hc_wipe(s->x_priv, sizeof s->x_priv);
}

static int is_legal(int op, int mod)
{
    switch (mod) {
    case MOD_PAKE: return op == OP_BIND || op == OP_AUTH_KEY_AGREEMENT;
    case MOD_EXCHANGE: return op == OP_BIND;
    case MOD_STS: return op == OP_AUTHENTICATE || op == OP_ADD || op == OP_REMOVE || op == OP_UNBIND || op == OP_SEC_CLONE;
    default: return 0;
    }
}

void hc_server_message(hc_server *s, const char *msg, size_t n, hc_out *o)
{
    hj *root; const hj *payload; int code, err = 0, silent = 0, mod, isreq, op = OP_NONE, rc;
    uint8_t chal[CH], epk[HC_MODP_LEN], kcf[32], buf[350];
    long cl = 0, el = 0, kl = 0, bl = 0;

    memset(o, 0, sizeof *o);
    o->result = -1; o->peer_error = -1; o->message = -1;
    if (s->finished) return;
    root = hj_parse(msg, n);
    /* the entry check of "message" is case-sensitive and must be an integer */
    if (!root || root->t != HJ_OBJ || hj_int(hj_get_exact(root, "message"), &code)) {
        hj_free(root);
        finish(s); o->input_error = 1;
        return;
    }
    o->message = code;
    if (code == M_INFORM) {
        const hj *p = hj_get_exact(root, "payload"); int ec;
        o->peer_error = hj_int(hj_get_exact(p, "errorCode"), &ec) ? E_INPUT : ec;
        hj_free(root);
        finish(s); o->result = HC_END_FAILED;
        return;
    }
    /* from here the library reads fields case-insensitively */
    if (hj_int(field(root, "message"), &code)) code = -1;
    payload = field(root, "payload");
    if (code == -1 || !payload) { err = E_BUILD_OBJECT; goto out; }

    /* parse */
    switch (code) {
    case M_PAKE_REQ: {
        int sup;
        if (payload->t != HJ_OBJ || int_field(payload, "operationCode", &op) || op == -1 || version_ok(payload, &sup)) { err = E_BUILD_OBJECT; goto out; }
        op = op == OP_BIND || op == OP_AUTH_KEY_AGREEMENT ? op : OP_INVALID;
        break;
    }
    case M_PAKE_CONFIRM:
        if (payload->t != HJ_OBJ || (cl = hex_field(payload, "challenge", chal, CH)) < 0 ||
            (kl = hex_field(payload, "kcfData", kcf, 32)) < 0 || (el = hex_field(payload, "epk", epk, HC_MODP_LEN)) < 0) {
            err = E_BUILD_OBJECT; goto out;
        }
        break;
    case M_EXCHANGE_REQ:
        if (payload->t != HJ_OBJ || (bl = hex_field(payload, "exAuthInfo", buf, 350)) <= 0) { err = E_BUILD_OBJECT; goto out; }
        break;
    case M_STS_START: {
        int sup;
        if (payload->t != HJ_OBJ || int_field(payload, "operationCode", &op) || op == -1 ||
            (cl = hex_field(payload, "challenge", chal, CH)) < 0 || (el = hex_field(payload, "epk", epk, 32)) < 0 ||
            version_ok(payload, &sup)) { err = E_BUILD_OBJECT; goto out; }
        op = op == OP_AUTHENTICATE || op == OP_ADD || op == OP_REMOVE || op == OP_UNBIND || op == OP_SEC_CLONE ? op : OP_INVALID;
        break;
    }
    case M_STS_ACK:
        if (payload->t != HJ_OBJ || (bl = hex_field(payload, "authData", buf, 256)) < 0) { err = E_BUILD_OBJECT; goto out; }
        break;
    case M_PAKE_RSP: case M_PAKE_CONFIRM_RSP: case M_EXCHANGE_RSP: case M_STS_START_RSP: case M_STS_ACK_RSP: {
        int bad = payload->t != HJ_OBJ, sup;
        if (!bad && code == M_PAKE_RSP)
            bad = hex_field(payload, "challenge", chal, CH) < 0 || hex_field(payload, "salt", chal, CH) < 0 ||
                  hex_field(payload, "epk", epk, HC_MODP_LEN) < 0 || version_ok(payload, &sup);
        else if (!bad && code == M_PAKE_CONFIRM_RSP) bad = hex_field(payload, "kcfData", kcf, 32) < 0;
        else if (!bad && code == M_STS_START_RSP)
            bad = hex_field(payload, "authData", buf, 256) < 0 || hex_field(payload, "challenge", chal, CH) < 0 ||
                  hex_field(payload, "salt", chal, CH) < 0 || hex_field(payload, "epk", epk, 32) < 0 || version_ok(payload, &sup);
        else if (!bad && code == M_STS_ACK_RSP) bad = hex_field(payload, "authReturn", buf, 256) < 0;
        else if (!bad && code == M_EXCHANGE_RSP) bad = hex_field(payload, "exAuthInfo", buf, 350) <= 0;
        if (bad) { err = E_BUILD_OBJECT; goto out; }
        break;
    }
    case M_ADD_REQ: case M_REMOVE_REQ: case M_ADD_RSP: case M_REMOVE_RSP: case M_CLONE_START: case M_CLONE_ACK:
        err = E_BUILD_OBJECT; goto out;
    default:
        err = E_UNKNOWN_MESSAGE; goto out;
    }

    /* navigate + check */
    switch (code & 0x7fff) {
    case M_PAKE_REQ: case M_PAKE_CONFIRM: mod = MOD_PAKE; break;
    case M_EXCHANGE_REQ: mod = MOD_EXCHANGE; break;
    case M_STS_START: case M_STS_ACK: mod = MOD_STS; break;
    default: mod = MOD_OTHER;
    }
    isreq = !(code & 0x8000);
    {
        int ok = mod == MOD_PAKE || mod == MOD_STS
            ? s->state == S_INIT || s->state == S_KEY_AGREEMENT || s->last == S_INIT || s->last == S_KEY_AGREEMENT
            : s->state == S_KEY_AGREEMENT || s->state == S_OPERATION || s->last == S_KEY_AGREEMENT || s->last == S_OPERATION;
        if (!ok) { err = E_STATE; goto out; }
    }
    if (op == OP_INVALID) { err = E_OPCODE; goto out; }
    if (op == OP_NONE) {
        if (!is_legal(s->op, mod)) { err = E_INCONSISTENT; goto out; }
    } else {
        int confirmed = op == OP_BIND ? s->have_pin : op == OP_AUTHENTICATE ? s->peer_trusted : 0;
        if (!confirmed) { err = E_SERVICE_CONFIRM; goto out; }
        s->op = op;
    }
    /* build the sub-protocol object */
    if (mod == MOD_PAKE) {
        if (isreq) { if (!s->have_pake) { if (s->have_sts) { err = E_REPEATED_REFERENCE; goto out; } s->have_pake = 1; } }
        else if (!s->pake_client) { if (s->have_sts) { err = E_REPEATED_REFERENCE; goto out; } s->pake_client = 1; }
    } else if (mod == MOD_STS) {
        if (isreq) { if (!s->have_sts) { if (s->have_pake || s->pake_client) { err = E_REPEATED_REFERENCE; goto out; } s->have_sts = 1; } }
        else { err = E_REPEATED_REFERENCE; goto out; }
    }
    /* process */
    switch (code) {
    case M_PAKE_REQ: rc = pake_start(s, payload, o); break;
    case M_PAKE_CONFIRM: rc = pake_end(s, chal, (size_t)cl, epk, (size_t)el, kcf, (size_t)kl, o); break;
    case M_EXCHANGE_REQ: rc = exchange(s, buf, (size_t)bl, o); break;
    case M_STS_START: rc = sts_start(s, chal, (size_t)cl, epk, (size_t)el, payload, o); break;
    case M_STS_ACK: rc = sts_end(s, buf, (size_t)bl, o); break;
    case M_PAKE_RSP: case M_PAKE_CONFIRM_RSP: rc = E_PROTOCOL_STATE; break;
    case M_EXCHANGE_RSP: rc = E_PAKE_OBJECT; silent = 1; break;
    default: rc = E_INNER;
    }
    if (rc) { err = rc; goto out; }

    /* result */
    {
        int mapped = -1, target = -1, result;
        if (code == M_PAKE_REQ || code == M_STS_START) { mapped = HC_KEY_AGREEMENT_PROCESSING; target = S_KEY_AGREEMENT; }
        else if (code == M_PAKE_CONFIRM || code == M_STS_ACK) { mapped = HC_KEY_AGREEMENT_END; target = S_OPERATION; }
        else if (code == M_EXCHANGE_REQ) { mapped = HC_END_SUCCESS; target = S_OVER; }
        if (target >= 0) {
            if (target == S_OPERATION && (s->op == OP_AUTHENTICATE || s->op == OP_AUTH_KEY_AGREEMENT)) {
                sset(s, S_OVER); result = HC_END_SUCCESS;
            } else { sset(s, target); result = mapped; }
            o->result = result;
            if (result == HC_END_SUCCESS) {
                if (s->have_out_key) { memcpy(o->key, s->out_key, HC_KEY_LEN); o->have_key = 1; }
                else { o->result = HC_END_FAILED; o->local_error = E_INNER; }
                finish(s);
            }
        }
    }
    hj_free(root);
    return;
out:
    hj_free(root);
    o->local_error = err;
    if (!silent) reply_inform(o, err); else o->reply_len = 0;
    sset(s, S_OVER);
    finish(s);
    o->result = HC_END_FAILED;
}
