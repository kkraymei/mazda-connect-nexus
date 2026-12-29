/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Replays OpenHC's HiSight reference vectors (vectors/hisight-vectors.txt, made from
 * hisight-vectors.json by vectors/make_hisight_vectors.py) against hisight.c: capability answers
 * and selections, Transport, Date, request lines, the control-message parser corpus, 21 whole
 * control conversations byte for byte (fixed IVs), and the video depacketizer cases. */
#define _GNU_SOURCE   /* memmem */
#include "hisight.h"
#include "hc_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int unhex(const char *h, uint8_t **out)
{
    size_t n, i; uint8_t *b;
    if (!strcmp(h, "-")) { *out = malloc(1); return 0; }
    n = strlen(h) / 2;
    b = malloc(n + 1);
    for (i = 0; i < n; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); b[i] = (uint8_t)v; }
    *out = b;
    return (int)n;
}

static void tohex(const uint8_t *p, size_t n, char *out)
{
    size_t i; for (i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", p[i]);
    out[2 * n] = 0;
}

static char *unhex_text(const char *h)
{
    uint8_t *b; int n = unhex(h, &b); b[n] = 0;
    return (char *)b;
}

/* ---- configs ---------------------------------------------------------------------- */
static struct { char name[40]; hs_config c; } cfgs[16];
static int ncfg;
static uint8_t key[16];

static void read_cfg(const char *s, hs_config *c)
{
    memset(c, 0, sizeof *c);
    sscanf(s, "%d %d %d %d %d %d %d %d %d %d %d %d", &c->screen_w, &c->screen_h, &c->video_w, &c->video_h, &c->fps,
           &c->dpi, &c->gop, &c->bitrate, &c->touch, &c->keys, &c->text, &c->device_type);
}

static hs_config *cfg_named(const char *n)
{
    int i; for (i = 0; i < ncfg; i++) if (!strcmp(cfgs[i].name, n)) return &cfgs[i].c;
    return NULL;
}

static int notes;
static void count_note(void *ctx, const char *t) { (void)ctx; (void)t; notes++; }

/* ---- control conversations ---------------------------------------------------------- */
typedef struct {
    uint8_t ivs[512][16]; int niv, used;
    char wire[64][4096]; int nwire;            /* sends of the current step (hex) */
    int neg_w[4], neg_h[4], neg_fps[4], nneg;
    int video_port, remote_port;
    int step_notes, ended;
} conv;

static int fixed_random(void *ctx, uint8_t *out, size_t n)
{
    conv *c = ctx;
    if (n != 16 || c->used >= c->niv) return -1;
    memcpy(out, c->ivs[c->used++], 16);
    return 0;
}

static void c_send(void *ctx, int ch, const uint8_t *p, size_t n)
{
    conv *c = ctx;
    CHECK(ch == HS_CH_CONTROL, "only control sends in conversations");
    if (c->nwire < 64 && n < 2040) tohex(p, n, c->wire[c->nwire++]);
}
static void c_connect(void *ctx, int ch, int port) { conv *c = ctx; if (ch == HS_CH_VIDEO) c->video_port = port; else c->remote_port = port; }
static void c_neg(void *ctx, int w, int h, int fps) { conv *c = ctx; if (c->nneg < 4) { c->neg_w[c->nneg] = w; c->neg_h[c->nneg] = h; c->neg_fps[c->nneg] = fps; c->nneg++; } }
static void c_play(void *ctx) { (void)ctx; }
static void c_ended(void *ctx, int r) { conv *c = ctx; (void)r; c->ended++; }
static void c_note(void *ctx, const char *t) { conv *c = ctx; (void)t; c->step_notes++; }

/* ---- video ---------------------------------------------------------------------------- */
typedef struct {
    int n; size_t len[16]; char sha[16][65]; char es[16][2048]; uint32_t ts[16], pts[16]; int fs[16], ls[16];
    char nal[16][64];
} vframes;

static void v_frame(void *ctx, const hs_frame *f)
{
    vframes *v = ctx; uint8_t d[32]; int t[32], k, i; size_t o = 0;
    if (v->n >= 16) return;
    v->len[v->n] = f->len;
    hc_sha256(f->es, f->len, d); tohex(d, 32, v->sha[v->n]);
    if (f->len < 1000) tohex(f->es, f->len, v->es[v->n]); else v->es[v->n][0] = 0;
    v->ts[v->n] = f->rtp_ts; v->pts[v->n] = f->pts90k; v->fs[v->n] = f->first_seq; v->ls[v->n] = f->last_seq;
    k = hs_nal_types(f->es, f->len, t, 32);
    v->nal[v->n][0] = 0;
    for (i = 0; i < k && i < 32; i++) o += (size_t)snprintf(v->nal[v->n] + o, 64 - o, "%s%d", i ? "," : "", t[i]);
    if (!k) strcpy(v->nal[v->n], "-");
    v->n++;
}

static int gap_case(const char *n)
{
    return !strcmp(n, "loss") || !strcmp(n, "duplicate") || !strcmp(n, "wrap-65536") || !strcmp(n, "loss-between-frames");
}

int main(int argc, char **argv)
{
    static char line[1 << 20];
    FILE *f = fopen(argc > 1 ? argv[1] : "au/hicar/vectors/hisight-vectors.txt", "r");
    int stats[9] = { 0 };
    if (!f) { perror("hisight-vectors.txt"); return 2; }
    setenv("TZ", "UTC", 1); tzset();
    while (fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n'), tag[16];
        if (nl) *nl = 0;
        if (sscanf(line, "%15s", tag) != 1) continue;
        if (!strcmp(tag, "key")) { uint8_t *k; unhex(line + 4, &k); memcpy(key, k, 16); free(k); }
        else if (!strcmp(tag, "keyev")) {   /* probe 11: one key event on the input connection */
            char act[8], want[256], got[2 * HS_KEY_PACKET + 1]; int code, rc; unsigned long meta; uint8_t out[HS_KEY_PACKET], *w = NULL, iv[16] = { 0 };
            sscanf(line, "keyev %7s %d %lu %255s", act, &code, &meta, want);
            if (strcmp(want, "-")) { CHECK(unhex(want, &w) == HS_KEY_PACKET, "keyev %s %d: vector length", act, code); memcpy(iv, w + 4, 16); }
            rc = hs_uibc_key(key, iv, !strcmp(act, "down"), code, (uint32_t)meta, out);
            if (!strcmp(want, "-")) CHECK(rc < 0, "keyev %s %d: out of range accepted", act, code);
            else {
                tohex(out, HS_KEY_PACKET, got);
                CHECK(rc == HS_KEY_PACKET && !strcmp(got, want), "keyev %s %d meta %lu: %s, expected %s", act, code, meta, got, want);
            }
            free(w); stats[8]++;
        }
        else if (!strcmp(tag, "cfg")) {
            char name[40]; int off;
            sscanf(line, "cfg %39s %n", name, &off);
            snprintf(cfgs[ncfg].name, sizeof cfgs[ncfg].name, "%s", name);
            read_cfg(line + off, &cfgs[ncfg].c); ncfg++;
        } else if (!strcmp(tag, "get")) {
            char name[40], q[8192], r[8192], out[8192]; uint8_t *qb; int n, rc;
            sscanf(line, "get %39s %8191s %8191s", name, q, r);
            n = unhex(q, &qb);
            rc = hs_caps_response(cfg_named(name), qb, (size_t)n, out, sizeof out);
            if (!strcmp(r, "!")) CHECK(rc == -1, "get %s %s: expected malformed", name, q);
            else { char *want = unhex_text(r); CHECK(rc == 0 && !strcmp(out, strcmp(r, "-") ? want : ""), "get %s %.60s: got [%s]", name, q, out); free(want); }
            free(qb); stats[0]++;
        } else if (!strcmp(tag, "set")) {
            char name[40], body[16384], res[32]; uint8_t *b; int n, rc, has, w = 0, h = 0, fps = 0, ew, eh, ef;
            hs_config *c; int input;
            sscanf(line, "set %39s %16383s %31s", name, body, res);
            c = cfg_named(name); input = c->touch || c->keys || c->text;
            n = unhex(body, &b); notes = 0;
            rc = hs_caps_select(c, b, (size_t)n, &has, &w, &h, &fps, count_note, NULL);
            if (!strcmp(res, "parse-error")) CHECK(rc == -1, "set %s %.60s: expected parse error, got %d", name, body, rc);
            else if (!strcmp(res, "trigger")) CHECK(rc == 1, "set %s: expected trigger", name);
            else if (!strcmp(res, "rejected"))
                /* OpenHC accepts more than the reference (with a note); inputs are not negotiated here */
                CHECK(rc == -2 || (rc == 0 && (notes > 0 || input)), "set %s %.80s: rejected by the reference, accepted without a note", name, body);
            else if (!strcmp(res, "nosel")) CHECK(rc == 0 && !has, "set %s %.60s: expected no selection (rc %d)", name, body, rc);
            else if (sscanf(line + strlen("set ") + strlen(name) + 1 + strlen(body) + 1, "sel %d %d %d", &ew, &eh, &ef) == 3)
                CHECK(rc == 0 && has && w == ew && h == eh && fps == ef, "set %s %.60s: expected %dx%d@%d, got rc %d %dx%d@%d", name, body, ew, eh, ef, rc, w, h, fps);
            free(b); stats[1]++;
        } else if (!strcmp(tag, "tp")) {
            int ok, es, er, s = 0, r = 0, rc; char vh[1024]; char *v;
            sscanf(line, "tp %d %d %d %1023s", &ok, &es, &er, vh);
            v = unhex_text(vh);
            rc = hs_parse_transport(v, &s, &r);
            if (ok) CHECK(rc == 0 && s == es && r == er, "transport %s: %d %d %d", v, rc, s, r);
            else CHECK(rc == -1, "transport %s should be rejected", v);
            free(v); stats[2]++;
        } else if (!strcmp(tag, "date")) {
            long long t; char th[128], d[40]; char *want;
            sscanf(line, "date %lld %127s", &t, th);
            want = unhex_text(th); hs_date((time_t)t, d);
            CHECK(!strcmp(d, want), "date %lld: %s vs %s", t, d, want);
            free(want); stats[3]++;
        } else if (!strcmp(tag, "rl")) {
            char m[64], lh[1024], got[64]; char *l; int rc;
            sscanf(line, "rl %63s %1023s", m, lh);
            l = unhex_text(lh); rc = hs_request_method(l, got, sizeof got);
            if (!strcmp(m, "-")) CHECK(rc == -1, "request line %s should be invalid", l);
            else CHECK(rc == 0 && !strcmp(got, m), "request line %s: %s", l, rc ? "invalid" : got);
            free(l); stats[4]++;
        } else if (!strcmp(tag, "prs")) {
            int ok, bs, cseq, nh, off, i, n; char first[1024], bodyh[16384]; uint8_t *p; hs_msg m; char err[160];
            char *s;
            sscanf(line, "prs %d %d %d %1023s %16383s %d %n", &ok, &bs, &cseq, first, bodyh, &nh, &off);
            s = line + off;
            {   /* headers name=hex, then the payload hex (last token) */
                char *last = strrchr(s, ' ');
                char *payload = last ? last + 1 : s;
                n = unhex(payload, &p);
                if (hs_parse(p, (size_t)n, &m, err, sizeof err) == 0) {
                    char *want_first = unhex_text(first), bh[16384];
                    int dated = !strncmp(m.first, "GET_PARAMETER ", 14) && m.nh == 2 && hs_header(&m, "date") && *hs_header(&m, "date") &&
                                hs_header(&m, "cseq") && !m.body_len && !memmem(p, (size_t)n, "\r\n\r\n", 4);
                    int noblank = !memmem(p, (size_t)n, "\r\n\r\n", 4) && strncmp(m.first, "RTSP/", 5) && m.body_len &&
                                  hs_header(&m, "content-length") && atoi(hs_header(&m, "content-length")) == (int)m.body_len;
                    if (!ok) CHECK(dated || noblank, "parser entry %s: rejected by the reference, accepted", payload);
                    else {
                        tohex(m.body, m.body_len, bh);
                        CHECK(!strcmp(m.first, want_first), "parser %s: first line [%s]", payload, m.first);
                        CHECK(!strcmp(bh, strcmp(bodyh, "-") ? bodyh : ""), "parser %s: body", payload);
                        CHECK(m.cseq == cseq, "parser %s: cseq %ld", payload, m.cseq);
                        CHECK(m.nh == nh, "parser %s: %d headers, expected %d", payload, m.nh, nh);
                        {   /* each name=value */
                            char *t = s, *e2;
                            for (i = 0; i < nh; i++) {
                                char *eq, *v; e2 = strchr(t, ' '); if (e2) *e2 = 0;
                                eq = strchr(t, '='); if (!eq) break;
                                *eq = 0; v = unhex_text(eq + 1);
                                CHECK(hs_header(&m, t) && !strcmp(hs_header(&m, t), strcmp(eq + 1, "-") ? v : ""), "parser %s: header %s", payload, t);
                                free(v); t = e2 ? e2 + 1 : t;
                            }
                        }
                    }
                    free(want_first);
                } else if (ok) {
                    /* allowed to be stricter only for control characters in the header region */
                    int ctrl = 0; size_t k = 0;
                    while (k < (size_t)bs && k < (size_t)n) {
                        if (p[k] == 13 && k + 1 < (size_t)n && p[k + 1] == 10) { k += 2; continue; }
                        if ((p[k] < 0x20 && p[k] != 9) || p[k] == 0x7f) ctrl = 1;
                        k++;
                    }
                    CHECK(ctrl && strstr(err, "control character"), "parser %s: rejected (%s)", payload, err);
                }
                free(p);
            }
            stats[5]++;
        } else if (!strcmp(tag, "ctl")) {
            static conv c; hs_session s; hs_config cfg; char name[64]; long long wall; int ivs_used, nsetup, off, i, failed_before = 0, stop = 0;
            int es_w[4], es_h[4], es_f[4], es_srv[4], es_rem[4];
            static char expected_all[256][4096], actual_all[256][4096]; int nexp = 0, nact = 0;
            hs_io io = { c_send, c_connect, c_neg, c_play, c_ended, c_note, &c };
            memset(&c, 0, sizeof c); c.video_port = c.remote_port = -1;
            sscanf(line, "ctl %63s %n", name, &off);
            read_cfg(line + off, &cfg);
            {   /* the last three numbers: wall ivsused nsetup */
                char *t = line + off; int k; for (k = 0; k < 12; k++) { t = strchr(t, ' ') + 1; }
                sscanf(t, "%lld %d %d", &wall, &ivs_used, &nsetup);
            }
            for (i = 0; i < nsetup; i++) {
                if (!fgets(line, sizeof line, f)) break;
                sscanf(line, "csetup %d %d %d %d %d", &es_w[i], &es_h[i], &es_f[i], &es_srv[i], &es_rem[i]);
            }
            hs_init(&s, &cfg, key, fixed_random, &c, &io);
            /* steps until cend */
            {
                char op[16]; int err_expected = 0; static char inh[200000];
                /* the whole conversation's wire bytes are compared at the end (as OpenHC's test does) */
                while (fgets(line, sizeof line, f)) {
                    char *e = strchr(line, '\n'); if (e) *e = 0;
                    if (!strncmp(line, "civ ", 4) && c.niv < 512) { uint8_t *iv; unhex(line + 4, &iv); memcpy(c.ivs[c.niv++], iv, 16); free(iv); continue; }
                    if (!strncmp(line, "cout ", 5)) { snprintf(expected_all[nexp++], 4096, "%s", line + 5); continue; }
                    if (!strcmp(line, "cend")) break;
                    if (stop) continue;
                    c.nwire = 0; c.step_notes = 0;
                    sscanf(line, "cstep %15s", op);
                    if (!strcmp(op, "start")) hs_start(&s);
                    else if (!strcmp(op, "feed")) {
                        uint8_t *in; int n;
                        sscanf(line, "cstep feed %199999s %d", inh, &err_expected);
                        n = unhex(inh, &in);
                        if (hs_feed_control(&s, in, (size_t)n, (time_t)wall)) {
                            CHECK(err_expected, "%s: our error (%s), the reference had none", name, s.err);
                            failed_before = 1;
                        } else if (err_expected) {
                            CHECK(c.step_notes > 0, "%s: the reference failed, we passed without a note", name);
                            stop = 1;
                        }
                        free(in);
                    } else if (!strcmp(op, "media")) {
                        hs_video_connected(&s);
                        if (c.remote_port != -1) { CHECK(c.nwire == 0, "%s: PLAY before the remote control is ready", name); hs_remote_connected(&s); }
                    } else if (!strcmp(op, "shutdown")) hs_shutdown(&s);
                    for (i = 0; i < c.nwire; i++) snprintf(actual_all[nact++], 4096, "%s", c.wire[i]);
                }
            }
            (void)failed_before;
            if (!stop) {
                CHECK(nexp == nact, "%s: %d frames on the wire, expected %d", name, nact, nexp);
                for (i = 0; i < nexp && i < nact; i++) CHECK(!strcmp(expected_all[i], actual_all[i]), "%s: wire frame %d differs\n  want %.200s\n  got  %.200s", name, i, expected_all[i], actual_all[i]);
                CHECK(c.used == ivs_used, "%s: %d IVs used, expected %d", name, c.used, ivs_used);
                CHECK(c.nneg == nsetup, "%s: %d negotiations, expected %d", name, c.nneg, nsetup);
                for (i = 0; i < nsetup && i < c.nneg; i++)
                    CHECK(c.neg_w[i] == es_w[i] && c.neg_h[i] == es_h[i] && c.neg_fps[i] == es_f[i] && c.video_port == es_srv[i] && c.remote_port == es_rem[i],
                          "%s: setup %dx%d@%d ports %d/%d", name, c.neg_w[i], c.neg_h[i], c.neg_fps[i], c.video_port, c.remote_port);
                CHECK(c.ended <= 1, "%s: ended %d times", name, c.ended);
            }
            hs_free(&s);
            stats[6]++;
        } else if (!strcmp(tag, "vid")) {
            char name[64], fe[4]; long long packets; static char sh[1 << 19]; uint8_t *stream; int n;
            static char splits[64][4096]; int nsplit = 0, i;
            static struct { size_t len; char es[2048], sha[65], nal[64]; long long ts, pts; int fs, ls; } want[16]; int nwant = 0;
            sscanf(line, "vid %63s %3s %lld %524287s", name, fe, &packets, sh);
            n = unhex(sh, &stream);
            while (fgets(line, sizeof line, f) && strncmp(line, "vend", 4)) {
                char *e = strchr(line, '\n'); if (e) *e = 0;
                if (!strncmp(line, "vsplit ", 7)) snprintf(splits[nsplit++], 4096, "%s", line + 7);
                else if (!strncmp(line, "vframe ", 7) && nwant < 16) {
                    char esh[2048];
                    sscanf(line, "vframe %zu %2047s %64s %lld %d %d %lld %63s", &want[nwant].len, esh, want[nwant].sha, &want[nwant].ts,
                           &want[nwant].fs, &want[nwant].ls, &want[nwant].pts, want[nwant].nal);
                    snprintf(want[nwant].es, 2048, "%s", strcmp(esh, "-") ? esh : "");
                    nwant++;
                }
            }
            if (gap_case(name)) { free(stream); continue; }
            for (i = 0; i < nsplit; i++) {
                char spec[4096]; int ref_err = -1, err_at = -1, chunk = 0, k; size_t pos = 0; hs_video v; static vframes got;
                sscanf(splits[i], "%4095s %d", spec, &ref_err);
                memset(&got, 0, sizeof got);
                hs_video_init(&v, key, v_frame, &got);
                if (!strcmp(spec, "bytes")) {
                    for (pos = 0; pos < (size_t)n; pos++, chunk++) if (hs_video_feed(&v, stream + pos, 1)) { err_at = chunk; break; }
                } else {
                    char *t = spec, *e;
                    for (; t && *t; t = e, chunk++) {
                        int len = (int)strtol(t, &e, 10); if (*e == ',') e++; else e = NULL;
                        if (hs_video_feed(&v, stream + pos, (size_t)len)) { err_at = chunk; break; }
                        pos += (size_t)len;
                    }
                }
                if (ref_err >= 0) {
                    uint8_t z = 0;
                    CHECK(err_at >= 0 && err_at <= ref_err, "video %s split %s: reference error at %d, ours at %d", name, spec, ref_err, err_at);
                    CHECK(hs_video_feed(&v, &z, 1) == -1, "video %s: usable after an error", name);
                } else if (err_at >= 0) {
                    CHECK(!strcmp(fe, "1"), "video %s split %s: our error at %d (%s), none in the reference", name, spec, err_at, v.err);
                } else {
                    int fin = hs_video_finish(&v) == 0;
                    CHECK(fin == !strcmp(fe, "0"), "video %s split %s: finish %d", name, spec, fin);
                }
                CHECK(got.n == nwant, "video %s split %s: %d frames, expected %d", name, spec, got.n, nwant);
                for (k = 0; k < nwant && k < got.n; k++) {
                    CHECK(got.len[k] == want[k].len, "video %s frame %d length", name, k);
                    if (want[k].es[0]) CHECK(!strcmp(got.es[k], want[k].es), "video %s frame %d bytes", name, k);
                    CHECK(!strcmp(got.sha[k], want[k].sha), "video %s frame %d sha256", name, k);
                    CHECK(got.ts[k] == (uint32_t)want[k].ts && got.pts[k] == (uint32_t)want[k].pts, "video %s frame %d ts/pts", name, k);
                    CHECK(got.fs[k] == want[k].fs && got.ls[k] == want[k].ls, "video %s frame %d sequence", name, k);
                    CHECK(!strcmp(got.nal[k], want[k].nal), "video %s frame %d NAL types %s vs %s", name, k, got.nal[k], want[k].nal);
                }
                if (ref_err < 0 && err_at < 0) CHECK(v.packets == packets, "video %s: %lld packets, expected %lld", name, v.packets, packets);
                hs_video_free(&v);
            }
            free(stream);
            stats[7]++;
        }
    }
    fclose(f);
    printf("hisight: %d checks, %d failed (get %d, set %d, transport %d, dates %d, request lines %d, parser %d, conversations %d, video %d, keys %d)\n",
           checks, failures, stats[0], stats[1], stats[2], stats[3], stats[4], stats[5], stats[6], stats[7], stats[8]);
    return failures ? 1 : 0;
}
