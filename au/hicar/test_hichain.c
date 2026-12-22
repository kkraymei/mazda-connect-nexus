/* SPDX-License-Identifier: AGPL-3.0-or-later
 * hichain.c against vectors/accessory-vectors.json: the car role of OpenHarmony
 * deviceauth_lite, run with an injected random sequence (SHA-256(seed || BE32(i))
 * concatenated), must send the same bytes, report the same results and derive
 * the same session key. Also the envelope vectors (hc_auth.c) and the trust file.
 * Run from the repository root. */
#include "hichain.h"
#include "hc_auth.h"
#include "hc_crypto.h"
#include "hc_json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { char seed[64]; uint8_t block[32]; int pos, counter; size_t drawn; } seqrand;
static void seq_init(seqrand *r, const char *seed) { memset(r, 0, sizeof *r); snprintf(r->seed, sizeof r->seed, "%s", seed); r->pos = 32; }
static int seq_draw(void *ctx, uint8_t *out, size_t n)
{
    seqrand *r = ctx; size_t i;
    for (i = 0; i < n; i++) {
        if (r->pos == 32) {
            uint8_t m[68]; size_t sl = strlen(r->seed);
            memcpy(m, r->seed, sl);
            m[sl] = (uint8_t)(r->counter >> 24); m[sl + 1] = (uint8_t)(r->counter >> 16);
            m[sl + 2] = (uint8_t)(r->counter >> 8); m[sl + 3] = (uint8_t)r->counter;
            hc_sha256(m, sl + 4, r->block);
            r->counter++; r->pos = 0;
        }
        out[i] = r->block[r->pos++];
    }
    r->drawn += n;
    return 0;
}

static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb"); char *b; long k;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); k = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f); b[*n] = 0; fclose(f);
    return b;
}

static const char *str(const hj *o, const char *k) { const hj *v = hj_get_exact(o, k); return v && v->t == HJ_STR ? v->s : NULL; }

static void hex(const uint8_t *p, size_t n, char *out) { size_t i; for (i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", p[i]); }

static const hj *V;
static const char *CAR, *PHONE, *PIN;

/* Run one phone->car message list; outputs / results / key collected. */
typedef struct { char *out[16]; int nout; int res[16]; int nres; char key[33]; int peer_err, input_err; } run;

static void play(hc_trust *t, const char *seed, const char *pin, const hj *inputs, run *r, size_t *drawn, int *init_ok)
{
    hc_server s; seqrand rn; const hj *m;
    memset(r, 0, sizeof *r); r->peer_err = -1;
    seq_init(&rn, seed);
    *init_ok = hc_server_init(&s, CAR, PHONE, pin, t, seq_draw, &rn) == 0;
    if (!*init_ok) return;
    for (m = inputs->child; m; m = m->next) {
        hc_out o; const char *text = m->t == HJ_STR ? m->s : str(m, "message");
        hc_server_message(&s, text, strlen(text), &o);
        if (o.reply_len && r->nout < 16) { r->out[r->nout] = malloc(o.reply_len + 1); memcpy(r->out[r->nout++], o.reply, o.reply_len + 1); }
        if (o.result >= 0 && r->nres < 16) r->res[r->nres++] = o.result;
        if (o.have_key) hex(o.key, 16, r->key);
        if (o.peer_error >= 0) r->peer_err = o.peer_error;
        if (o.input_error) r->input_err = 1;
    }
    hc_server_free(&s);
    *drawn = rn.drawn;
}

static void free_run(run *r) { int i; for (i = 0; i < r->nout; i++) free(r->out[i]); }

/* phone messages of a scenario as a fake input array */
static void scenario(const char *name, hc_trust *t, const char *pin, size_t want_drawn)
{
    const hj *sc = hj_get_exact(V, name), *msgs = hj_get_exact(sc, "messages"), *m, *res;
    hj in = { HJ_ARR, 0, 0, 0, 0, NULL, 0, NULL, NULL, NULL };
    hj *items[16]; int ni = 0, i, k = 0, ok; run r; size_t drawn = 0;
    for (m = msgs->child; m; m = m->next) {
        if (strcmp(str(m, "from"), "phone")) continue;
        items[ni] = calloc(1, sizeof(hj)); items[ni]->t = HJ_STR; items[ni]->s = (char *)str(m, "message");
        if (ni) items[ni - 1]->next = items[ni];
        ni++;
    }
    in.child = items[0];
    play(t, str(sc, "carSeed"), pin, &in, &r, &drawn, &ok);
    CHECK(ok, "%s: init", name);
    for (m = msgs->child; m; m = m->next) {
        if (strcmp(str(m, "from"), "car")) continue;
        CHECK(k < r.nout && !strcmp(r.out[k], str(m, "message")), "%s: car message %d differs:\n  got  %.200s\n  want %.200s",
              name, k, k < r.nout ? r.out[k] : "(none)", str(m, "message"));
        k++;
    }
    CHECK(k == r.nout, "%s: %d car messages, %d sent", name, k, r.nout);
    res = hj_get_exact(sc, "carResults");
    i = 0;
    for (m = res->child; m; m = m->next, i++) CHECK(i < r.nres && r.res[i] == (int)m->ival, "%s: result %d", name, i);
    CHECK(i == r.nres, "%s: %d results, %d reported", name, i, r.nres);
    if (str(sc, "sessionKey")) CHECK(!strcmp(r.key, str(sc, "sessionKey")), "%s: session key %s", name, r.key);
    if (want_drawn) CHECK(drawn == want_drawn, "%s: drew %zu random bytes, want %zu", name, drawn, want_drawn);
    for (i = 0; i < ni; i++) { items[i]->s = NULL; free(items[i]); }
    free_run(&r);
}

static void probes(const hc_trust *paired)
{
    const hj *p, *list = hj_get_exact(V, "probes");
    int n = 0, bad = 0;
    for (p = list->child; p; p = p->next) {
        hc_trust t; run r; size_t drawn; int ok, i = 0, mism = 0; const hj *m;
        const hj *pinv = hj_get_exact(p, "carPin");
        const char *pin = pinv && pinv->t == HJ_STR ? pinv->s : NULL;
        if (!strcmp(str(p, "store"), "paired")) t = *paired; else memset(&t, 0, sizeof t);
        play(&t, str(p, "carSeed"), pin, hj_get_exact(p, "inputs"), &r, &drawn, &ok);
        for (m = hj_get_exact(p, "outputs")->child; m; m = m->next, i++)
            if (i >= r.nout || strcmp(r.out[i], m->s)) mism = 1;
        if (i != r.nout) mism = 1;
        i = 0;
        for (m = hj_get_exact(p, "results")->child; m; m = m->next, i++)
            if (i >= r.nres || r.res[i] != (int)m->ival) mism = 1;
        if (i != r.nres) mism = 1;
        for (m = hj_get_exact(p, "errors")->child; m; m = m->next) {
            const char *src = str(m, "source"); int code = (int)hj_get_exact(m, "code")->ival;
            if (!strcmp(src, "peer_inform") && r.peer_err != code) mism = 1;
            if (!strcmp(src, "input") && !r.input_err) mism = 1;
        }
        n++;
        if (mism) {
            bad++;
            printf("  probe %s differs: sent %d (%.80s) results", str(p, "name"), r.nout, r.nout ? r.out[0] : "");
            for (i = 0; i < r.nres; i++) printf(" %d", r.res[i]);
            printf("\n");
        }
        free_run(&r);
    }
    checks += n; fails += bad;
    printf("probes: %d, %d differ\n", n, bad);
}

static void trust_file(const hc_trust *t)
{
    char txt[2048], again[2048]; hc_trust u; size_t n = hc_trust_format(t, txt, sizeof txt);
    CHECK(n > 0 && hc_trust_parse(txt, n, &u) == 0, "trust round trip parses");
    CHECK(hc_trust_format(&u, again, sizeof again) == n && !memcmp(txt, again, n), "trust round trip is stable");
    CHECK(u.have_seed && u.npeers == 1 && hc_trust_find(&u, (const uint8_t *)PHONE, strlen(PHONE)) == 0, "trust content");
    CHECK(hc_trust_parse("", 0, &u) == 0 && !u.have_seed && !u.npeers, "empty store");
    CHECK(hc_trust_parse("seed 00\n", 8, &u) == -1, "short seed refused");
    CHECK(hc_trust_parse("bogus\n", 6, &u) == -1, "unknown line refused");
}

/* ---- envelope (hc_auth.c) -------------------------------------------------------------- */
typedef struct { char *sent[16]; int n; } sink;
static void sink_send(void *ctx, const char *b, size_t n)
{
    sink *k = ctx;
    if (k->n < 16) { k->sent[k->n] = malloc(n + 1); memcpy(k->sent[k->n], b, n); k->sent[k->n][n] = 0; k->n++; }
}
static void sink_note(void *ctx, const char *t) { (void)ctx; if (getenv("HC_TEST_NOTES")) printf("    note: %s\n", t); }

/* phone message in its envelope */
static size_t wrap(int op, const char *data, char *out, size_t cap)
{
    size_t o = (size_t)snprintf(out, cap, "{\"version\":\"P_1\",\"discover_type\":1,\"oper_type\":%d,\"data\":", op);
    o = hj_quote(out, o, cap, data, strlen(data));
    out[o++] = '}'; out[o] = 0;
    return o;
}

static void envelope(const char *scen, hc_trust *t, int has_pin, int want_status)
{
    const hj *env = hj_get_exact(V, "envelope"), *ci = hj_get_exact(env, "carInfo");
    const hj *sc = hj_get_exact(V, scen), *m, *want = hj_get_exact(hj_get_exact(env, "wrapped"), scen);
    ha_session a; seqrand rn; sink k = { { 0 }, 0 }; ha_io io = { sink_send, sink_note, &k };
    char buf[4096], hs[300]; size_t n; int st = HA_RUNNING, i;
    seq_init(&rn, str(sc, "carSeed"));
    CHECK(ha_init(&a, CAR, str(env, "version"), str(ci, "CAR_MODE_ID"), str(ci, "CAR_BRAND"), PIN, t, seq_draw, &rn) == 0, "%s: ha_init", scen);
    snprintf(hs, sizeof hs, "{\"deviceId\":\"%s\",\"has_pin\":%s,\"usb_connection\":true,\"x\":1}", PHONE, has_pin ? "true" : "false");
    n = wrap(1, hs, buf, sizeof buf);
    /* split delivery: the first half, then the rest with a second message glued on */
    st = ha_feed(&a, (const uint8_t *)buf, n / 2, &io);
    st = ha_feed(&a, (const uint8_t *)buf + n / 2, n - n / 2, &io);
    CHECK(k.n == 1 && !strcmp(k.sent[0], str(env, has_pin ? "handshakeWithPin" : "handshakeWithoutPin")),
          "%s: handshake answer\n  got  %s\n  want %s", scen, k.n ? k.sent[0] : "(none)", str(env, has_pin ? "handshakeWithPin" : "handshakeWithoutPin"));
    for (m = hj_get_exact(sc, "messages")->child; m && st == HA_RUNNING; m = m->next) {
        if (strcmp(str(m, "from"), "phone")) continue;
        n = wrap(3, str(m, "message"), buf, sizeof buf);
        st = ha_feed(&a, (const uint8_t *)buf, n, &io);
    }
    CHECK(st == want_status, "%s: status %d, want %d (%s)", scen, st, want_status, a.fail);
    i = 1;
    for (m = want->child; m; m = m->next, i++)
        CHECK(i < k.n && !strcmp(k.sent[i], m->s), "%s: wrapped message %d\n  got  %.160s\n  want %.160s", scen, i, i < k.n ? k.sent[i] : "(none)", m->s);
    CHECK(i == k.n, "%s: %d sent, want %d", scen, k.n, i);
    if (want_status == HA_SUCCEEDED) {
        char h[33]; hex(a.key, 16, h);
        CHECK(!strcmp(h, str(sc, "sessionKey")), "%s: envelope session key", scen);
    }
    for (i = 0; i < k.n; i++) free(k.sent[i]);
    ha_free(&a);
}

static void envelope_edges(hc_trust *paired)
{
    ha_session a; seqrand rn; sink k = { { 0 }, 0 }; ha_io io = { sink_send, sink_note, &k };
    hc_trust fresh; char buf[1024], hs[300]; size_t n; int i;
    memset(&fresh, 0, sizeof fresh);
    /* PIN-less reconnect from an unknown phone: refused, nothing sent */
    seq_init(&rn, "edge");
    ha_init(&a, CAR, "A_0", "00048000", "Mazda", "123456", &fresh, seq_draw, &rn);
    snprintf(hs, sizeof hs, "{\"deviceId\":\"%s\",\"has_pin\":false,\"usb_connection\":true}", PHONE);
    n = wrap(1, hs, buf, sizeof buf);
    CHECK(ha_feed(&a, (const uint8_t *)buf, n, &io) == HA_FAILED && k.n == 0, "unknown phone without PIN is refused silently");
    ha_free(&a);
    /* wireless handshake on the wired link */
    seq_init(&rn, "edge");
    ha_init(&a, CAR, "A_0", "00048000", "Mazda", "123456", &fresh, seq_draw, &rn);
    snprintf(hs, sizeof hs, "{\"deviceId\":\"%s\",\"has_pin\":true,\"usb_connection\":false}", PHONE);
    n = wrap(1, hs, buf, sizeof buf);
    CHECK(ha_feed(&a, (const uint8_t *)buf, n, &io) == HA_FAILED && k.n == 0, "usb_connection=false refused");
    ha_free(&a);
    /* has_pin as a string is malformed */
    seq_init(&rn, "edge");
    ha_init(&a, CAR, "A_0", "00048000", "Mazda", "123456", &fresh, seq_draw, &rn);
    snprintf(hs, sizeof hs, "{\"deviceId\":\"%s\",\"has_pin\":\"true\",\"usb_connection\":true}", PHONE);
    n = wrap(1, hs, buf, sizeof buf);
    CHECK(ha_feed(&a, (const uint8_t *)buf, n, &io) == HA_FAILED, "string has_pin refused");
    ha_free(&a);
    /* garbage before the object */
    seq_init(&rn, "edge");
    ha_init(&a, CAR, "A_0", "00048000", "Mazda", "123456", &fresh, seq_draw, &rn);
    CHECK(ha_feed(&a, (const uint8_t *)" \n x{}", 6, &io) == HA_FAILED, "non-object data refused");
    ha_free(&a);
    /* a repeated handshake before HiChain is answered again (once per handshake) */
    seq_init(&rn, "edge");
    ha_init(&a, CAR, "A_0", "00048000", "Mazda", "123456", paired, seq_draw, &rn);
    snprintf(hs, sizeof hs, "{\"deviceId\":\"%s\",\"has_pin\":false,\"usb_connection\":true}", PHONE);
    n = wrap(1, hs, buf, sizeof buf);
    ha_feed(&a, (const uint8_t *)buf, n, &io);
    CHECK(ha_feed(&a, (const uint8_t *)buf, n, &io) == HA_RUNNING && k.n == 2, "repeated handshake answered twice");
    ha_free(&a);
    /* a 4th handshake is too many */
    seq_init(&rn, "edge");
    ha_init(&a, CAR, "A_0", "00048000", "Mazda", "123456", paired, seq_draw, &rn);
    for (i = 0; i < 3; i++) ha_feed(&a, (const uint8_t *)buf, n, &io);
    CHECK(ha_feed(&a, (const uint8_t *)buf, n, &io) == HA_FAILED, "4th handshake refused");
    ha_free(&a);
    for (i = 0; i < k.n; i++) free(k.sent[i]);
}

/* 14.15: INPUT_FEATURES / PRIMARY_INPUT added to the car info (the knob for apps such as Petal Maps) */
static void car_info_extra(void)
{
    ha_session a; seqrand rn; hc_trust fresh; int i, r = 0;
    memset(&fresh, 0, sizeof fresh);
    seq_init(&rn, "info");
    ha_init(&a, CAR, "A_0", "0004CC06", "Mazda", "123456", &fresh, seq_draw, &rn);
    CHECK(ha_add_info(&a, "INPUT_FEATURES", "3") == 0 && ha_add_info(&a, "PRIMARY_INPUT", "2") == 0 &&
          !strcmp(a.info, "{\"CONNECT_ABILITY_KEY\":\"2\",\"CAR_MODE_ID\":\"0004CC06\",\"CAR_BRAND\":\"Mazda\","
                          "\"INPUT_FEATURES\":\"3\",\"PRIMARY_INPUT\":\"2\"}"), "car info + INPUT_FEATURES and PRIMARY_INPUT (%s)", a.info);
    for (i = 0; i < 100 && !r; i++) r = ha_add_info(&a, "K", "0123456789");
    CHECK(r == -1 && strlen(a.info) < sizeof a.info && a.info[strlen(a.info) - 1] == '}', "car info full: refused, still one JSON object");
    ha_free(&a);
}

int main(void)
{
    size_t n; char *text = slurp("au/hicar/vectors/accessory-vectors.json", &n);
    hj *root; hc_trust t;
    CHECK(text != NULL, "vectors file");
    if (!text) return 1;
    root = hj_parse(text, n);
    CHECK(root != NULL, "vectors parse");
    if (!root) return 1;
    V = root;
    CAR = str(root, "carAuthId"); PHONE = str(root, "phoneAuthId"); PIN = str(root, "pin");

    memset(&t, 0, sizeof t);
    scenario("pair", &t, PIN, 108);    /* identity 32 + salt 16 + challenge 16 + exponent 32 + nonce 12 */
    CHECK(t.have_seed && t.npeers == 1, "pairing stored the identity and the phone");
    {
        hc_trust paired = t, w;
        scenario("sts", &t, NULL, 0);
        memset(&w, 0, sizeof w);
        scenario("wrongPin", &w, PIN, 0);
        CHECK(!w.have_seed && !w.npeers, "a failed pairing stores nothing");
        probes(&paired);
        trust_file(&paired);
        {
            hc_trust e = { 0 }, e2 = paired, e3 = { 0 };
            envelope("pair", &e, 1, HA_SUCCEEDED);
            CHECK(e.npeers == 1, "envelope pairing stored the phone");
            envelope("sts", &e2, 0, HA_SUCCEEDED);
            envelope("wrongPin", &e3, 1, HA_FAILED);
            envelope_edges(&paired);
        }
    }
    car_info_extra();
    hj_free(root); free(text);
    printf("hichain: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
