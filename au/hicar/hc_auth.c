/* SPDX-License-Identifier: AGPL-3.0-or-later
 * See hc_auth.h. */
#include "hc_auth.h"
#include "hc_crypto.h"
#include "hc_json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void note(const ha_io *io, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
static void note(const ha_io *io, const char *fmt, ...)
{
    char t[300]; va_list ap;
    if (!io->note) return;
    va_start(ap, fmt); vsnprintf(t, sizeof t, fmt, ap); va_end(ap);
    io->note(io->ctx, t);
}

static int fail(ha_session *a, const ha_io *io, const char *why)
{
    snprintf(a->fail, sizeof a->fail, "%s", why);
    note(io, "auth failed: %s", why);
    a->status = HA_FAILED;
    return a->status;
}

int ha_init(ha_session *a, const char *self, const char *version, const char *model, const char *brand,
            const char *pin, hc_trust *trust, hc_rand_fn rnd, void *rctx)
{
    size_t o = 0;
    memset(a, 0, sizeof *a);
    if (strlen(self) > HC_MAX_ID || !*self || strlen(version) >= sizeof a->version || !*version) return -1;
    if (strlen(pin) != 6 || strspn(pin, "0123456789") != 6) return -1;
    snprintf(a->self_id, sizeof a->self_id, "%s", self);
    snprintf(a->version, sizeof a->version, "%s", version);
    memcpy(a->pin, pin, 7);
    /* car info: all values are strings; CONNECT_ABILITY_KEY 2 = wired */
    o = (size_t)snprintf(a->info, sizeof a->info, "{\"CONNECT_ABILITY_KEY\":\"2\",\"CAR_MODE_ID\":");
    o = hj_quote(a->info, o, sizeof a->info, model, strlen(model));
    if (!o || o + 14 >= sizeof a->info) return -1;
    memcpy(a->info + o, ",\"CAR_BRAND\":", 13); o += 13;
    o = hj_quote(a->info, o, sizeof a->info, brand, strlen(brand));
    if (!o || o + 2 >= sizeof a->info) return -1;
    a->info[o++] = '}'; a->info[o] = 0;
    a->trust = trust; a->rnd = rnd; a->rctx = rctx;
    a->status = HA_RUNNING;
    return 0;
}

int ha_add_info(ha_session *a, const char *key, const char *value)
{
    char tmp[sizeof a->info];
    size_t o = strlen(a->info);
    if (!o || a->info[o - 1] != '}') return -1;
    memcpy(tmp, a->info, o - 1); o--;
    if (o + 1 >= sizeof tmp) return -1;
    tmp[o++] = ',';
    o = hj_quote(tmp, o, sizeof tmp, key, strlen(key));
    if (!o || o + 1 >= sizeof tmp) return -1;
    tmp[o++] = ':';
    o = hj_quote(tmp, o, sizeof tmp, value, strlen(value));
    if (!o || o + 2 >= sizeof tmp) return -1;
    tmp[o++] = '}'; tmp[o] = 0;
    memcpy(a->info, tmp, o + 1);
    return 0;
}

void ha_free(ha_session *a)
{
    if (a->have_srv) hc_server_free(&a->srv);
    hc_wipe(a, sizeof *a);
}

/* {"version":V,"discover_type":1,"oper_type":T,"data":D  (no closing brace) */
static size_t head(const ha_session *a, int op, const char *data, size_t dn, char *out, size_t cap)
{
    size_t o = (size_t)snprintf(out, cap, "{\"version\":");
    o = hj_quote(out, o, cap, a->version, strlen(a->version));
    if (!o) return 0;
    o += (size_t)snprintf(out + o, cap - o, ",\"discover_type\":1,\"oper_type\":%d,\"data\":", op);
    if (o >= cap) return 0;
    return hj_quote(out, o, cap, data, dn);
}

static int printable_id(const hj *v)
{
    size_t i;
    if (!v || v->t != HJ_STR || v->slen < 1 || v->slen > HC_MAX_ID) return 0;
    for (i = 0; i < v->slen; i++) if (v->s[i] < ' ' || v->s[i] > '~') return 0;
    return 1;
}

static int handshake(ha_session *a, const hj *root, const hj *data, const ha_io *io)
{
    hj *body = hj_parse(data->s, data->slen);
    const hj *hp = hj_get_exact(body, "has_pin"), *usb = hj_get_exact(body, "usb_connection");
    const hj *id = hj_get_exact(body, "deviceId"), *ver = hj_get_exact(root, "version");
    const hj *m;
    char out[2048], keys[256]; size_t o, k = 0; int has_pin, trusted;
    if (!body || body->t != HJ_OBJ) { hj_free(body); return fail(a, io, "handshake data is not a JSON object"); }
    /* which fields the phone sent (names only) */
    for (m = body->child; m && k + 40 < sizeof keys; m = m->next) k += (size_t)snprintf(keys + k, sizeof keys - k, "%s%s", k ? "," : "", m->key);
    keys[k] = 0;
    if (!hp || hp->t != HJ_BOOL || !usb || usb->t != HJ_BOOL) { hj_free(body); return fail(a, io, "has_pin / usb_connection missing or not boolean"); }
    has_pin = hp->b;
    snprintf(a->phone_version, sizeof a->phone_version, "%s", ver && ver->t == HJ_STR ? ver->s : "(none)");
    note(io, "phone handshake: has_pin=%d usb_connection=%d version=\"%s\" fields: %s", has_pin, usb->b, a->phone_version, keys);
    if (a->handshakes && (a->hichain_seen || a->handshakes >= 3)) {
        hj_free(body);
        return fail(a, io, a->hichain_seen ? "handshake repeated after the HiChain exchange started" : "more than 3 handshakes");
    }
    if (!printable_id(id)) { hj_free(body); return fail(a, io, "deviceId must be 1..64 printable ASCII characters"); }
    if (a->handshakes && strcmp(id->s, a->phone_id)) { hj_free(body); return fail(a, io, "repeated handshake with another deviceId"); }
    if (a->handshakes) note(io, "phone repeated the handshake (%d); answering this one", a->handshakes + 1);
    a->handshakes++;
    snprintf(a->phone_id, sizeof a->phone_id, "%s", id->s);
    if (!usb->b) { hj_free(body); return fail(a, io, "phone says usb_connection=false on the wired link"); }
    hj_free(body);
    if (a->have_srv) { hc_server_free(&a->srv); a->have_srv = 0; }
    if (hc_server_init(&a->srv, a->self_id, a->phone_id, has_pin ? a->pin : NULL, a->trust, a->rnd, a->rctx))
        return fail(a, io, "cannot start the HiChain server");
    a->have_srv = 1;
    trusted = a->srv.peer_trusted;
    note(io, "this phone is %s", trusted ? "trusted (paired before)" : "not paired yet");
    if (!has_pin && !trusted) return fail(a, io, "phone wants a PIN-less reconnect, but it is not paired with this unit");
    a->mode = has_pin ? HA_MODE_PIN : HA_MODE_TRUSTED;
    o = head(a, 1, a->info, strlen(a->info), out, sizeof out);
    if (!o) return fail(a, io, "answer too long");
    o += (size_t)snprintf(out + o, sizeof out - o, ",\"usb_connection\":true");
    if (has_pin) o += (size_t)snprintf(out + o, sizeof out - o, ",\"pin_code\":\"%s\"", a->pin);
    if (o + 2 >= sizeof out) return fail(a, io, "answer too long");
    out[o++] = '}';
    io->send(io->ctx, out, o);
    note(io, "handshake answered (%s; car info %s)", has_pin ? "first pairing, PIN handed over" : "trusted reconnect", a->info);
    hc_wipe(out, sizeof out);
    return HA_RUNNING;
}

static const char *code_name(int m)
{
    switch (m) {
    case 0x0001: return "PAKE request"; case 0x0002: return "PAKE confirm"; case 0x0003: return "key exchange";
    case 0x0011: return "STS start"; case 0x0012: return "STS ack";
    case 0x8001: return "PAKE response"; case 0x8002: return "PAKE confirm response"; case 0x8003: return "key exchange response";
    case 0x8011: return "STS start response"; case 0x8012: return "STS ack response"; case 0x8080: return "error notice";
    default: return "?";
    }
}

static int hichain(ha_session *a, const hj *data, const ha_io *io)
{
    hc_out o;
    if (!a->have_srv) return fail(a, io, "HiChain data before the handshake");
    a->hichain_seen = 1;
    hc_server_message(&a->srv, data->s, data->slen, &o);
    note(io, "HiChain rx 0x%04X (%s, %zu bytes)%s%s", (unsigned)(o.message < 0 ? 0 : o.message),
         o.message < 0 ? "unreadable" : code_name(o.message), data->slen, o.reply_len ? ", answering" : "",
         o.result >= 0 ? "" : "");
    if (o.reply_len) {
        char compact[2048], out[4096]; size_t cn = hj_compact(o.reply, o.reply_len, compact, sizeof compact), n;
        int rm = -1; hj *r = hj_parse(o.reply, o.reply_len);
        hj_int(hj_get_exact(r, "message"), &rm); hj_free(r);
        n = cn ? head(a, 3, compact, cn, out, sizeof out) : 0;
        if (!n || n + 2 >= sizeof out) return fail(a, io, "HiChain answer too long");
        out[n++] = '}';
        io->send(io->ctx, out, n);
        note(io, "HiChain tx 0x%04X (%s, %zu bytes)", (unsigned)rm, code_name(rm), cn);
    }
    if (a->srv.trust_changed && !a->trust_changed) { a->trust_changed = 1; note(io, "pairing record updated: unit identity + this phone's public key"); }
    if (o.input_error) return fail(a, io, "HiChain message unreadable (no integer \"message\")");
    if (o.peer_error >= 0) {
        char t[64]; snprintf(t, sizeof t, "phone reported HiChain error %d", o.peer_error);
        return fail(a, io, t);
    }
    if (o.result == HC_END_FAILED) {
        char t[64]; snprintf(t, sizeof t, "HiChain error %d on our side", o.local_error);
        return fail(a, io, t);
    }
    if (o.result >= 0) note(io, "HiChain result %d", o.result);
    if (o.result == HC_END_SUCCESS && o.have_key) {
        memcpy(a->key, o.key, HC_KEY_LEN);
        a->status = HA_SUCCEEDED;
        note(io, "authenticated (%s), 16-byte session key derived", a->mode == HA_MODE_PIN ? "PIN pairing" : "trusted reconnect");
    }
    return a->status;
}

static int message(ha_session *a, const char *text, size_t n, const ha_io *io)
{
    hj *root = hj_parse(text, n); const hj *op, *data; int oper, r;
    if (!root || root->t != HJ_OBJ) { hj_free(root); return fail(a, io, "auth message is not valid JSON"); }
    op = hj_get_exact(root, "oper_type"); data = hj_get_exact(root, "data");
    if (hj_int(op, &oper)) { hj_free(root); return fail(a, io, "no integer oper_type"); }
    if (!data || data->t != HJ_STR) { hj_free(root); return fail(a, io, "no string data"); }
    if (oper == 1) r = handshake(a, root, data, io);
    else if (oper == 3) r = hichain(a, data, io);
    else { char t[48]; snprintf(t, sizeof t, "unsupported oper_type %d", oper); r = fail(a, io, t); }
    hj_free(root);
    return r;
}

int ha_feed(ha_session *a, const uint8_t *p, size_t n, const ha_io *io)
{
    size_t i;
    for (i = 0; i < n && a->status == HA_RUNNING; i++) {
        char c = (char)p[i]; long end;
        if (!a->have && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) continue;
        if (!a->have && c != '{') return fail(a, io, "auth data does not start with a JSON object");
        if (a->have >= sizeof a->buf - 1) return fail(a, io, "auth message longer than 10240 bytes");
        a->buf[a->have++] = c;
        if (c != '}' && c != ']') continue;
        end = hj_object_end(a->buf, a->have);
        if (end < 0) return fail(a, io, "auth data framing");
        if (end == 0) continue;
        message(a, a->buf, (size_t)end, io);
        a->have = 0;
    }
    return a->status;
}
