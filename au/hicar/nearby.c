/* SPDX-License-Identifier: AGPL-3.0-or-later
 * HiCar nearby control channel, car side, plaintext only. See nearby.h. */
#include "nearby.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>

void nb_buf_init(nb_buf *b, uint8_t *storage, size_t cap)
{
    b->p = storage; b->len = 0; b->cap = cap; b->err = 0;
}

void nb_put(nb_buf *b, const void *data, size_t n)
{
    if (b->err) return;
    if (n > b->cap - b->len) { b->err = 1; return; }
    if (n) memcpy(b->p + b->len, data, n);
    b->len += n;
}

void nb_ea(nb_buf *b, uint32_t v)
{
    uint8_t o[5]; size_t n = 0;
    if (v > 0x0fffffff) { b->err = 1; return; }
    while (v >= 128) { o[n++] = (uint8_t)(v & 127); v >>= 7; }
    o[n++] = (uint8_t)(v | 128);
    nb_put(b, o, n);
}

void nb_tlv(nb_buf *b, uint32_t tag, const void *v, size_t n)
{
    nb_ea(b, tag); nb_ea(b, (uint32_t)n); nb_put(b, v, n);
}

int nb_ea_decode(const uint8_t *p, size_t n, uint32_t *val)
{
    uint32_t v = 0; size_t i;
    for (i = 0; i < 4; i++) {
        if (i == n) return 0;
        v |= (uint32_t)(p[i] & 127) << (7 * i);
        if (p[i] & 128) { *val = v; return (int)i + 1; }
    }
    return -1;
}

uint16_t nb_crc16_arc(const uint8_t *p, size_t n)
{
    unsigned c = 0; size_t i; int j;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (j = 0; j < 8; j++) c = (c >> 1) ^ ((c & 1) ? 0xa001 : 0);
    }
    return (uint16_t)c;
}

size_t nb_frame_encode(uint32_t type, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    nb_buf b; uint16_t crc; uint8_t c[2];
    if (plen > NB_MAX_PAYLOAD) return 0;
    nb_buf_init(&b, out, cap);
    nb_put(&b, "\x7f", 1);
    nb_ea(&b, type);
    nb_tlv(&b, 0, NULL, 0);          /* flag 0, no value: "80 80" */
    nb_ea(&b, (uint32_t)plen);
    nb_put(&b, payload, plen);
    if (b.err) return 0;
    crc = nb_crc16_arc(out, b.len);
    c[0] = (uint8_t)crc; c[1] = (uint8_t)(crc >> 8);
    nb_put(&b, c, 2);
    return b.err ? 0 : b.len;
}

int nb_frame_decode(const uint8_t *p, size_t n, nb_frame *f)
{
    size_t pos = 1; int k; uint32_t v;
    if (n == 0) return 0;
    if (p[0] != 0x7f) return -1;
#define EA_FIELD(dst) do { \
        k = nb_ea_decode(p + pos, n - pos, &v); \
        if (k < 0) return -1; \
        if (k == 0) return 0; \
        pos += (size_t)k; \
        dst = v; \
    } while (0)
    EA_FIELD(f->type);
    EA_FIELD(f->flag);
    EA_FIELD(f->flaglen);
    if (f->flaglen > NB_MAX_FLAGVAL) return -1;
    if (n - pos < f->flaglen) return 0;
    f->flagval = p + pos; pos += f->flaglen;
    EA_FIELD(f->plen);
#undef EA_FIELD
    if (f->plen > NB_MAX_PAYLOAD) return -1;
    if (n - pos < f->plen + 2) return 0;
    f->payload = p + pos; pos += f->plen;
    if (nb_crc16_arc(p, pos) != (uint16_t)(p[pos] | p[pos + 1] << 8)) return -1;
    return (int)(pos + 2);
}

int nb_tlv_next(const uint8_t *p, size_t n, size_t *pos, nb_item *it)
{
    int k; uint32_t len;
    if (*pos >= n) return 0;
    k = nb_ea_decode(p + *pos, n - *pos, &it->tag);
    if (k <= 0) return -1;
    *pos += (size_t)k;
    k = nb_ea_decode(p + *pos, n - *pos, &len);
    if (k <= 0) return -1;
    *pos += (size_t)k;
    if (len > n - *pos) return -1;
    it->v = p + *pos; it->n = len;
    *pos += len;
    return 1;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int nb_parse_model(const char *hex8, nb_identity *id)
{
    uint8_t b[4]; int i;
    if (strlen(hex8) != 8) return -1;
    for (i = 0; i < 4; i++) {
        int h = hexval(hex8[2 * i]), l = hexval(hex8[2 * i + 1]);
        if (h < 0 || l < 0) return -1;
        b[i] = (uint8_t)(h << 4 | l);
    }
    memset(id, 0, sizeof *id);
    memcpy(id->model, b, 3); id->sub = b[3];
    return 0;
}

int nb_parse_bt(const char *t, uint8_t bt[6])
{
    int i;
    if (strlen(t) != 17) return -1;
    for (i = 0; i < 6; i++) {
        int h = hexval(t[3 * i]), l = hexval(t[3 * i + 1]);
        if (h < 0 || l < 0 || (i < 5 && t[3 * i + 2] != ':')) return -1;
        bt[i] = (uint8_t)(h << 4 | l);
    }
    return 0;
}

void nb_hex(const uint8_t *p, size_t n, int upper, char *out)
{
    const char *d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) { out[2 * i] = d[p[i] >> 4]; out[2 * i + 1] = d[p[i] & 15]; }
    out[2 * n] = 0;
}

void nb_bt_text(const uint8_t bt[6], char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", bt[0], bt[1], bt[2], bt[3], bt[4], bt[5]);
}

void nb_device_id(const nb_identity *id, uint8_t out[32])
{
    static const uint8_t unavailable[6] = { 2, 0, 0, 0, 0, 0 };
    const uint8_t *bt = id->id_bt_set ? id->id_bt : id->bt;
    uint8_t raw[10]; char text[21];
    memcpy(raw, id->model, 3); raw[3] = id->sub;
    if (memcmp(bt, unavailable, 6) == 0) memset(raw + 4, 0, 6);
    else memcpy(raw + 4, bt, 6);
    nb_hex(raw, 10, 1, text);
    sha256(text, 20, out);
}

static int canonical_ipv4(const char *s)
{
    int parts = 0, digits = 0, val = 0; const char *c;
    for (c = s;; c++) {
        if (*c >= '0' && *c <= '9') {
            if (digits == 1 && val == 0) return 0;   /* leading zero */
            val = val * 10 + (*c - '0'); digits++;
            if (val > 255) return 0;
        } else if (*c == '.' || *c == 0) {
            if (!digits) return 0;
            parts++; digits = 0; val = 0;
            if (*c == 0) break;
        } else return 0;
    }
    return parts == 4;
}

int nb_carinfo(const nb_identity *id, const char *ip, uint32_t port, uint8_t out[NB_CARINFO_LEN])
{
    static const uint8_t head[9] = { 1, 0, 0, 1, 1, 0, 0, 1, 1 };
    uint8_t did[32], p4[4];
    nb_buf b;
    if (strlen(ip) != 14 || !canonical_ipv4(ip) || port < 1 || port > 65535) return -1;
    nb_device_id(id, did);
    p4[0] = (uint8_t)port; p4[1] = (uint8_t)(port >> 8); p4[2] = 0; p4[3] = 0;
    nb_buf_init(&b, out, NB_CARINFO_LEN);
    nb_put(&b, "hwnearby", 8);
    nb_put(&b, "\x5b\x00", 2);
    nb_put(&b, head, 9);
#define F(tag, v, n) do { uint8_t t[2] = { tag, (uint8_t)(n) }; nb_put(&b, t, 2); nb_put(&b, v, n); } while (0)
    F(1, id->model, 3);
    F(2, &id->sub, 1);
    F(3, did, 32);
    F(4, id->bt, 6);
    F(6, ip, 14);
    F(7, p4, 4);
#undef F
    return (b.err || b.len != NB_CARINFO_LEN) ? -1 : 0;
}

int nb_cm_answer(const uint8_t *payload, size_t n, const nb_identity *id, int decline,
                 nb_buf *reply, nb_cm_info *info)
{
    size_t pos = 0; nb_item it; int r;
    info->version = -1; info->enc_request = -1;
    info->summary = 0; info->bt_request = 0; info->unknown = 0;
    while ((r = nb_tlv_next(payload, n, &pos, &it)) == 1) {
        switch (it.tag) {
        case 1: {
            uint32_t v = 0; size_t i;
            for (i = 0; i < it.n && i < 4; i++) v |= (uint32_t)it.v[i] << (8 * i);
            info->version = (long)v;
            nb_tlv(reply, 2, "\x02", 1);
            break;
        }
        case 3: {
            uint8_t did[32]; char text[65];
            nb_device_id(id, did); nb_hex(did, 32, 1, text);
            info->summary = 1;
            nb_tlv(reply, 4, text, 64);
            break;
        }
        case 5: {
            uint8_t v;
            if (it.n < 1) return -1;
            info->enc_request = it.v[0];
            v = decline ? 0 : it.v[0];
            nb_tlv(reply, 6, &v, 1);
            break;
        }
        case 7: {
            char text[18];
            nb_bt_text(id->bt, text);
            info->bt_request = 1;
            nb_tlv(reply, 8, text, 17);
            break;
        }
        case 2: case 4: case 6: case 8: case 15:
            break;   /* answers and connectId need no reply */
        default:
            info->unknown++;
        }
    }
    return (r < 0 || reply->err) ? -1 : 0;
}

int nb_sock_parse(const uint8_t *v, size_t n, nb_sock_req *r)
{
    size_t pos = 0; int k; uint32_t len;
#define EA_AT(dst) do { k = nb_ea_decode(v + pos, n - pos, &dst); if (k <= 0) return -1; pos += (size_t)k; } while (0)
    if (n == 0) return -1;
    EA_AT(r->channel);
    EA_AT(r->business);
    EA_AT(len);
    if (len > n - pos) return -1;
    r->tag = v + pos; r->taglen = len; pos += len;
    EA_AT(r->protocol);
    r->has_uuid = 0;
    if (pos < n) {
        EA_AT(len);
        if (len != n - pos) return -1;
        r->has_uuid = 1;
    }
#undef EA_AT
    return 0;
}

void nb_sock_reject(const nb_sock_req *r, nb_buf *payload)
{
    uint8_t s[96]; nb_buf v;
    nb_buf_init(&v, s, sizeof s);
    nb_ea(&v, 1); nb_ea(&v, 0); nb_ea(&v, r->channel); nb_ea(&v, r->business);
    nb_ea(&v, (uint32_t)r->taglen); nb_put(&v, r->tag, r->taglen); nb_ea(&v, 0);
    if (v.err) { payload->err = 1; return; }
    nb_tlv(payload, 4, s, v.len);
}

void nb_sock_accept(const nb_sock_req *r, uint32_t port, nb_buf *payload)
{
    uint8_t s[96]; nb_buf v;
    nb_buf_init(&v, s, sizeof s);
    nb_ea(&v, 0); nb_ea(&v, port); nb_ea(&v, r->channel); nb_ea(&v, r->business);
    nb_ea(&v, (uint32_t)r->taglen); nb_put(&v, r->tag, r->taglen); nb_ea(&v, 1);
    if (v.err) { payload->err = 1; return; }
    nb_tlv(payload, 4, s, v.len);
}
