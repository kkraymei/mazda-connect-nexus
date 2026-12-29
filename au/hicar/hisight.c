/* SPDX-License-Identifier: AGPL-3.0-or-later
 * HiSight (HiCar screen projection), car side. See hisight.h. */
#include "hisight.h"
#include "hc_crypto.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- small text helpers ------------------------------------------------------------- */
static int is_space_tab(char c) { return c == ' ' || c == '\t'; }

/* trim spaces and tabs in place (s is NUL-terminated) */
static char *trim_st(char *s)
{
    size_t n;
    while (is_space_tab(*s)) s++;
    n = strlen(s);
    while (n && is_space_tab(s[n - 1])) s[--n] = 0;
    return s;
}

static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32); }

static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

/* decimal digits only, at most max_digits; -1 otherwise */
static long long decimal(const char *t, int max_digits)
{
    long long v = 0; int n = 0;
    if (!*t) return -1;
    for (; *t; t++, n++) {
        if (*t < '0' || *t > '9' || n >= max_digits) return -1;
        v = v * 10 + (*t - '0');
    }
    return v;
}

static void seterr(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!err || !cap) return;
    va_start(ap, fmt); vsnprintf(err, cap, fmt, ap); va_end(ap);
}

/* ---- control message parser ---------------------------------------------------------
 * The phones' messages are not all well-formed RTSP; these rules (and their exceptions: a
 * repeated status line, headers continued after a blank line, keep-alives and SETUP answers
 * without the blank line, a SET_PARAMETER body with an extra CRLF, a "Session/Range" tail with
 * bare LFs) follow OpenHC's RtspParser, which was fitted to real phones. */
#define MAX_LINES 1024
typedef struct { size_t start, end; } hs_line;

static const char *CONT_HEADERS[] = { "date", "server", "cseq", "require", "public", "content-type",
    "content-length", "transport", "session", "authneg", "trigger", NULL };

static int is_crlf(const uint8_t *p, size_t n, long at) { return at >= 0 && (size_t)at + 1 < n && p[at] == 13 && p[at + 1] == 10; }

static size_t split_lines(const uint8_t *p, size_t n, hs_line *items, size_t *tail, int *overflow)
{
    size_t k = 0, start = 0, i = 0;
    *overflow = 0;
    while (i + 1 < n) {
        if (p[i] == 13 && p[i + 1] == 10) {
            if (k == MAX_LINES) { *overflow = 1; break; }
            items[k].start = start; items[k].end = i; k++;
            i += 2; start = i;
        } else i++;
    }
    *tail = start;
    return k;
}

static int ascii_range(const uint8_t *p, size_t a, size_t b) { size_t i; for (i = a; i < b; i++) if (p[i] >= 0x80) return 0; return 1; }
static int ctrl_range(const uint8_t *p, size_t a, size_t b)
{
    size_t i; for (i = a; i < b; i++) if ((p[i] < 0x20 && p[i] != 9) || p[i] == 0x7f) return 1; return 0;
}

static int header_name_ok(const char *s)
{
    if (!*s) return 0;
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '-')) return 0;
    return 1;
}

const char *hs_header(const hs_msg *m, const char *lname)
{
    int i; for (i = 0; i < m->nh; i++) if (!strcmp(m->name[i], lname)) return m->value[i];
    return NULL;
}

static int is_rtsp_uri(const char *t)
{
    size_t i, n = strlen(t), aend;
    if (strncmp(t, "rtsp://", 7) || n == 7) return 0;
    for (i = 0; i < n; i++) if (t[i] < '!' || t[i] > '~') return 0;
    aend = n;
    for (i = 7; i < n; i++) if (t[i] == '/' || t[i] == '?' || t[i] == '#') { aend = i; break; }
    if (aend == 7) return 0;
    for (i = 7; i < aend; i++) if (t[i] == '[' || t[i] == ']') return 0;
    return 1;
}

int hs_request_method(const char *line, char *method, size_t cap)
{
    const char *fs = strchr(line, ' '), *ls = strrchr(line, ' ');
    char target[512]; size_t ml, tl; const char *c;
    if (!fs || fs == line || ls <= fs) return -1;
    if (strcmp(ls + 1, "RTSP/1.0")) return -1;
    ml = (size_t)(fs - line); tl = (size_t)(ls - fs - 1);
    for (c = line; c < fs; c++) if (!((*c >= 'A' && *c <= 'Z') || *c == '_')) return -1;
    if (tl >= sizeof target) return -1;
    memcpy(target, fs + 1, tl); target[tl] = 0;
    if (strcmp(target, "*") && !is_rtsp_uri(target)) return -1;
    if (method) { if (ml >= cap) return -1; memcpy(method, line, ml); method[ml] = 0; }
    return 0;
}

static int add_header(hs_msg *m, const char *name, const char *value)
{
    if (m->nh >= HS_MAX_HEADERS || strlen(name) >= sizeof m->name[0] || strlen(value) >= sizeof m->value[0]) return -1;
    snprintf(m->name[m->nh], sizeof m->name[0], "%s", name);
    snprintf(m->value[m->nh], sizeof m->value[0], "%s", value);
    m->nh++;
    return 0;
}

static int cseq_of(hs_msg *m)
{
    const char *v = hs_header(m, "cseq");
    long long c = v ? decimal(v, 10) : -1;
    if (c < 1 || c > INT_MAX) return -1;
    m->cseq = (long)c;
    return 0;
}

static int copy_text(const uint8_t *p, size_t a, size_t b, char *out, size_t cap)
{
    if (b - a >= cap) return -1;
    memcpy(out, p + a, b - a); out[b - a] = 0;
    return 0;
}

static int match_ic(const uint8_t *p, size_t n, size_t at, const char *t)
{
    size_t k, l = strlen(t);
    if (at + l > n) return 0;
    for (k = 0; k < l; k++) { int b = p[at + k]; if (b >= 'A' && b <= 'Z') b += 32; if (b != t[k]) return 0; }
    return 1;
}

/* "Session: X\nRange: npt=now-\n" after the blank line of a 200 (bare LFs) */
static int session_range_tail(const uint8_t *p, size_t n, size_t i, char *session, size_t cap)
{
    size_t vs; const char *rest = ": npt=now-\n";
    if (!match_ic(p, n, i, "session: ")) return 0;
    i += 9; vs = i;
    while (i < n && p[i] >= 0x21 && p[i] <= 0x7e) i++;
    if (i == vs || i >= n || p[i] != 10) return 0;
    if (copy_text(p, vs, i, session, cap)) return 0;
    i++;
    if (!match_ic(p, n, i, "range")) return 0;
    i += 5;
    if (i + strlen(rest) > n || memcmp(p + i, rest, strlen(rest))) return 0;
    return i + strlen(rest) == n;
}

/* one header line; only_known: after a blank line only the usual names may follow */
static int read_header(const uint8_t *p, hs_line l, hs_msg *m, int only_known, int *lineof, int index, char *err, size_t ec)
{
    char text[600], *colon, *v; int i;
    if (!ascii_range(p, l.start, l.end)) { seterr(err, ec, "header with a non-ASCII byte"); return -1; }
    if (ctrl_range(p, l.start, l.end)) { seterr(err, ec, "header with a control character"); return -1; }
    if (copy_text(p, l.start, l.end, text, sizeof text)) { seterr(err, ec, "header line too long"); return -1; }
    colon = strchr(text, ':');
    if (!colon) { seterr(err, ec, "header without a colon"); return -1; }
    *colon = 0; v = colon + 1;
    lower(text);
    if (!header_name_ok(text)) { seterr(err, ec, "bad header name"); return -1; }
    if (hs_header(m, text)) { seterr(err, ec, "repeated header %s", text); return -1; }
    if (only_known) {
        for (i = 0; CONT_HEADERS[i] && strcmp(CONT_HEADERS[i], text); i++) ;
        if (!CONT_HEADERS[i]) { seterr(err, ec, "unknown header after a blank line"); return -1; }
    }
    if (add_header(m, text, trim_st(v))) { seterr(err, ec, "too many or too long headers"); return -1; }
    lineof[m->nh - 1] = index;
    return 0;
}

#define AT_COMPLETE 1
#define AT_MORE 0
#define AT_ERR (-1)

static int is_set_parameter_footer(const uint8_t *p, size_t n, hs_msg *m, size_t bs, long declared)
{
    const char *ct = hs_header(m, "content-type"); char t[64] = "", meth[64];
    if (ct) { snprintf(t, sizeof t, "%s", ct); lower(t); }
    return declared >= 2 && n - bs == (size_t)declared + 2 && is_crlf(p, n, (long)(bs + declared - 2)) &&
           is_crlf(p, n, (long)(bs + declared)) && !strcmp(t, "text/parameters") && starts(m->first, "SET_PARAMETER ") &&
           hs_request_method(m->first, meth, sizeof meth) == 0 && !strcmp(meth, "SET_PARAMETER");
}

static int at_blank(const uint8_t *p, size_t n, hs_msg *m, size_t bs, int first_blank, char *err, size_t ec)
{
    size_t body_len = n - bs; const char *lt; long long declared; char sess[256];
    if (first_blank && !strcmp(m->first, "RTSP/1.0 200 OK") && !hs_header(m, "content-length") &&
        !hs_header(m, "content-type") && !hs_header(m, "session") && !hs_header(m, "range") &&
        session_range_tail(p, n, bs, sess, sizeof sess)) {
        if (cseq_of(m)) { seterr(err, ec, "no valid CSeq"); return AT_ERR; }
        if (add_header(m, "session", sess) || add_header(m, "range", "npt=now-")) { seterr(err, ec, "too many headers"); return AT_ERR; }
        m->body = p + n; m->body_len = 0;
        return AT_COMPLETE;
    }
    lt = hs_header(m, "content-length");
    if (!lt) {
        if (body_len) return AT_MORE;
        if (cseq_of(m)) { seterr(err, ec, "no valid CSeq"); return AT_ERR; }
        m->body = p + n; m->body_len = 0;
        return AT_COMPLETE;
    }
    declared = decimal(lt, 5);
    if (declared >= 0 && ((size_t)declared == body_len || is_set_parameter_footer(p, n, m, bs, (long)declared))) {
        if (cseq_of(m)) { seterr(err, ec, "no valid CSeq"); return AT_ERR; }
        m->body = p + bs; m->body_len = (size_t)declared;
        return AT_COMPLETE;
    }
    seterr(err, ec, "body length differs from Content-Length (%zu bytes after the blank line)", body_len);
    return AT_ERR;
}

static int printable_outside_crlf(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (p[i] == 13 && i + 1 < n && p[i + 1] == 10) { i += 2; continue; }
        if (p[i] != 9 && (p[i] < 0x20 || p[i] > 0x7e)) return 0;
        i++;
    }
    return 1;
}

static int parse_strict(const uint8_t *p, size_t n, hs_msg *m, char *err, size_t ec)
{
    static hs_line lines[MAX_LINES]; size_t nl, tail, index = 1; int overflow, blanks = 0, lineof[HS_MAX_HEADERS];
    memset(m, 0, sizeof *m);
    nl = split_lines(p, n, lines, &tail, &overflow);
    if (overflow) { seterr(err, ec, "too many lines"); return -1; }
    if (!nl) { seterr(err, ec, "no end of the first line"); return -1; }
    if (!ascii_range(p, lines[0].start, lines[0].end)) { seterr(err, ec, "first line with a non-ASCII byte"); return -1; }
    if (copy_text(p, lines[0].start, lines[0].end, m->first, sizeof m->first)) { seterr(err, ec, "first line too long"); return -1; }
    if (!strcmp(m->first, "RTSP/1.0 200 OK") && index < nl && lines[1].end - lines[1].start == lines[0].end &&
        !memcmp(p + lines[1].start, p, lines[0].end)) index++;
    for (; index < nl; index++) {
        if (lines[index].start == lines[index].end) {
            int r = at_blank(p, n, m, lines[index].end + 2, blanks == 0, err, ec);
            if (r == AT_COMPLETE) return 0;
            if (r == AT_ERR) return -1;
            blanks++;
        } else if (read_header(p, lines[index], m, blanks > 0, lineof, (int)index, err, ec)) return -1;
    }
    if (blanks) { seterr(err, ec, "body length differs from Content-Length"); return -1; }
    {   /* keep-alive without the blank line: "GET_PARAMETER rtsp://… RTSP/1.0", Date, CSeq */
        char meth[64];
        if (tail == n && starts(m->first, "GET_PARAMETER rtsp://") && m->nh == 2 && hs_header(m, "date") &&
            hs_header(m, "cseq") && printable_outside_crlf(p, n)) {
            if (hs_request_method(m->first, meth, sizeof meth)) { seterr(err, ec, "bad request line"); return -1; }
            if (!strcmp(meth, "GET_PARAMETER")) {
                if (cseq_of(m)) { seterr(err, ec, "no valid CSeq"); return -1; }
                m->body = p + n; m->body_len = 0;
                return 0;
            }
        }
    }
    {   /* SETUP answer without the blank line: Content-Length counts the Transport line */
        const char *ct = hs_header(m, "content-type"), *cl = hs_header(m, "content-length");
        char t[64] = ""; int i, lline = -1, tline = -1; long long declared;
        if (ct) { snprintf(t, sizeof t, "%s", ct); lower(t); }
        if (!strcmp(m->first, "RTSP/1.0 200 OK") && !strcmp(t, "text/parameters")) {
            declared = decimal(cl ? cl : "", 5);
            for (i = 0; i < m->nh; i++) {
                if (!strcmp(m->name[i], "content-length")) lline = lineof[i];
                if (!strcmp(m->name[i], "transport")) tline = lineof[i];
            }
            if (lline >= 0 && tline >= 0 && declared > 0 && tline == lline + 1 && (size_t)tline == nl - 1 && tail == n &&
                (size_t)declared == lines[tline].end + 2 - lines[tline].start) {
                if (cseq_of(m)) { seterr(err, ec, "no valid CSeq"); return -1; }
                m->body = p + n; m->body_len = 0;
                return 0;
            }
        }
    }
    seterr(err, ec, "no blank line after the headers");
    return -1;
}

/* A request with a body but no blank line before it: headers until the rest of the payload is
 * exactly Content-Length bytes. 1 = found. */
static int request_without_blank_line(const uint8_t *p, size_t n, hs_msg *m)
{
    static hs_line lines[MAX_LINES]; size_t nl, tail, k, i; int overflow; char meth[64];
    for (i = 0; i + 3 < n; i++) if (p[i] == 13 && p[i + 1] == 10 && p[i + 2] == 13 && p[i + 3] == 10) return 0;
    memset(m, 0, sizeof *m);
    nl = split_lines(p, n, lines, &tail, &overflow);
    if (overflow || !nl || !ascii_range(p, lines[0].start, lines[0].end)) return 0;
    if (copy_text(p, lines[0].start, lines[0].end, m->first, sizeof m->first)) return 0;
    if (hs_request_method(m->first, meth, sizeof meth)) return 0;
    for (k = 1; k <= nl; k++) {
        size_t bs = k < nl ? lines[k].start : tail;
        const char *cl = hs_header(m, "content-length");
        char text[600], *colon;
        if (cl) {
            long long declared = decimal(cl, 5);
            if (declared > 0 && n - bs == (size_t)declared && hs_header(m, "cseq")) {
                if (cseq_of(m)) return 0;
                m->body = p + bs; m->body_len = (size_t)declared;
                return 1;
            }
        }
        if (k == nl) break;
        if (!ascii_range(p, lines[k].start, lines[k].end) || ctrl_range(p, lines[k].start, lines[k].end)) return 0;
        if (copy_text(p, lines[k].start, lines[k].end, text, sizeof text)) return 0;
        colon = strchr(text, ':');
        if (!colon || colon == text) return 0;
        *colon = 0; lower(text);
        if (!header_name_ok(text) || hs_header(m, text)) return 0;
        if (add_header(m, text, trim_st(colon + 1))) return 0;
    }
    return 0;
}

int hs_parse(const uint8_t *p, size_t n, hs_msg *m, char *err, size_t errcap)
{
    hs_msg alt;
    if (parse_strict(p, n, m, err, errcap) == 0) return 0;
    if (request_without_blank_line(p, n, &alt)) { *m = alt; return 0; }
    return -1;
}

/* ---- Date header ------------------------------------------------------------------- */
void hs_date(time_t t, char out[40])
{
    static const char *wd[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(out, 40, "%04d-%02d-%02d %02d:%02d:%02d %s %s", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_hour < 12 ? "AM" : "PM", wd[tm.tm_wday]);
}

/* ---- text/parameters bodies -------------------------------------------------------- */
#define MAX_PARAMS 48
typedef struct { char name[64]; char value[1024]; } hs_param;

/* the body's lines (each ends in CRLF; trailing empty lines allowed, no empty middle line) */
static int param_lines(const uint8_t *b, size_t n, char *buf, size_t cap, char **lines, int max)
{
    size_t i; int k = 0; char *s, *e;
    if (!n) return 0;
    for (i = 0; i < n; i++) {
        if (b[i] >= 0x80) return -1;
        if ((b[i] < 0x20 && b[i] != 9 && b[i] != 13 && b[i] != 10) || b[i] == 0x7f) return -1;
    }
    if (n < 2 || b[n - 2] != 13 || b[n - 1] != 10 || n - 1 >= cap) return -1;
    memcpy(buf, b, n - 2); buf[n - 2] = 0;
    s = buf;
    for (;;) {
        e = strstr(s, "\r\n");
        if (k == max) return -1;
        lines[k++] = s;
        if (!e) break;
        *e = 0; s = e + 2;
    }
    while (k && !*lines[k - 1]) k--;
    for (i = 0; i < (size_t)k; i++)
        if (!*lines[i] || strchr(lines[i], '\r') || strchr(lines[i], '\n')) return -1;
    return k;
}

static const char *CAP_FIELDS[] = { "his_version", "his_video_formats", "his_audio_codecs", "his_uibc_capability",
    "his_vtp", "his_feature", "his_device_type", "his_media_capability", NULL };
static const char *META_FIELDS[] = { "his_audio_formats", "his_support_uwb", "his_support_temp_notify",
    "his_presentation_url", "his_extended_field", "his_player_controller_capability", NULL };
#define TRIGGER "his_trigger_method"

static int in_list(const char *s, const char **l) { for (; *l; l++) if (!strcmp(*l, s)) return 1; return 0; }

/* SET body: name -> value; unknown names are skipped (listed in *unknown) */
static int parameters(const uint8_t *b, size_t n, hs_param *out, int max, char *unknown, size_t ucap)
{
    static char buf[65536]; char *lines[256]; int nl = param_lines(b, n, buf, sizeof buf, lines, 256), i, j, k = 0;
    if (unknown && ucap) unknown[0] = 0;
    if (nl < 0) return -1;
    for (i = 0; i < nl; i++) {
        char *colon = strchr(lines[i], ':'), name[64]; int known, dup = 0;
        size_t nlen = colon ? (size_t)(colon - lines[i]) : strlen(lines[i]);
        if (nlen >= sizeof name) { if (!colon) return -1; nlen = sizeof name - 1; }
        memcpy(name, lines[i], nlen); name[nlen] = 0; lower(name);
        known = in_list(name, CAP_FIELDS) || in_list(name, META_FIELDS) || !strcmp(name, TRIGGER);
        for (j = 0; j < k; j++) if (!strcmp(out[j].name, name)) dup = 1;
        if (colon && !known && unknown) {
            size_t ul = strlen(unknown);
            if (ul + nlen + 4 < ucap) snprintf(unknown + ul, ucap - ul, "%s%s", ul ? "; " : "", name);
            continue;
        }
        if (!colon || !known || dup || k == max) return -1;
        snprintf(out[k].name, sizeof out[k].name, "%s", name);
        snprintf(out[k].value, sizeof out[k].value, "%s", colon + 1);
        { char *t = trim_st(out[k].value); memmove(out[k].value, t, strlen(t) + 1); }
        k++;
    }
    return k;
}

static const char *param(const hs_param *p, int n, const char *name)
{
    int i; for (i = 0; i < n; i++) if (!strcmp(p[i].name, name)) return p[i].value;
    return NULL;
}

/* ---- capabilities ------------------------------------------------------------------ */
int hs_caps_response(const hs_config *c, const uint8_t *q, size_t n, char *out, size_t cap)
{
    static char buf[65536]; char *lines[256], vf[256], uibc[256] = "", seen[64][64];
    int nl = param_lines(q, n, buf, sizeof buf, lines, 256), i, j, ns = 0; size_t o = 0;
    if (nl < 0) return -1;
    if (cap) out[0] = 0;
    o = (size_t)snprintf(vf, sizeof vf, "codecs 1;fps %d", c->fps);
    if (c->gop) o += (size_t)snprintf(vf + o, sizeof vf - o, ";gop %d", c->gop);
    if (c->bitrate) o += (size_t)snprintf(vf + o, sizeof vf - o, ";bitrate %d", c->bitrate);
    snprintf(vf + o, sizeof vf - o, ";dpi %d;scr-w %d;scr-h %d;width %d;height %d", c->dpi, c->screen_w, c->screen_h,
             c->video_w, c->video_h);
    if (c->touch || c->keys) {
        size_t u = (size_t)snprintf(uibc, sizeof uibc, "input_category_list=GENERIC;generic_cap_list=");
        if (c->touch) u += (size_t)snprintf(uibc + u, sizeof uibc - u, "left_point_down, left_point_up, left_move");
        if (c->keys) u += (size_t)snprintf(uibc + u, sizeof uibc - u, "%sleft_key_down, left_key_up", c->touch ? ", " : "");
        u += (size_t)snprintf(uibc + u, sizeof uibc - u, ";");
        if (c->text) snprintf(uibc + u, sizeof uibc - u, "vendor_cap_list=input_content;");
    }
    o = 0;
    for (i = 0; i < nl; i++) {
        char name[64]; size_t l = strlen(lines[i]); const char *v = NULL; char dev[64];
        if (l && lines[i][l - 1] == ':') l--;
        if (!l || l >= sizeof name) return -1;
        memcpy(name, lines[i], l); name[l] = 0;
        if (name[0] < 'a' || name[0] > 'z') return -1;
        for (j = 0; name[j]; j++) if (!((name[j] >= 'a' && name[j] <= 'z') || (name[j] >= '0' && name[j] <= '9') || name[j] == '_')) return -1;
        for (j = 0; j < ns; j++) if (!strcmp(seen[j], name)) return -1;
        if (ns < 64) snprintf(seen[ns++], sizeof seen[0], "%s", name);
        snprintf(dev, sizeof dev, "device_type %d;subtype 0;", c->device_type);
        if (!strcmp(name, "his_version")) v = "1.1";
        else if (!strcmp(name, "his_video_formats")) v = vf;
        else if (!strcmp(name, "his_feature")) v = "input_feature_set=;";
        else if (!strcmp(name, "his_device_type")) v = dev;
        else if (!strcmp(name, "his_uibc_capability") && uibc[0]) v = uibc;
        if (!v) continue;
        if (o + strlen(name) + strlen(v) + 5 >= cap) return -1;
        o += (size_t)snprintf(out + o, cap - o, "%s: %s\r\n", name, v);
    }
    return 0;
}

static void notef(void (*note)(void *, const char *), void *ctx, const char *fmt, ...)
{
    char t[600]; va_list ap;
    if (!note) return;
    va_start(ap, fmt); vsnprintf(t, sizeof t, fmt, ap); va_end(ap);
    note(ctx, t);
}

static int dec_or_null(const char *t)
{
    long long v; if (!*t || strlen(t) > 10) return -1;
    v = decimal(t, 10);
    return v < 0 || v > INT_MAX ? -1 : (int)v;
}

/* The video format selection, read leniently ("name number" items separated by ';'). */
static void video_fields(const char *value, int *codecs, int *width, int *height, int *fps, int *skipped)
{
    static const char *known[] = { "codecs", "fps", "gop", "bitrate", "vbr-min", "vbr-max", "dpi", "scr-w", "scr-h",
                                   "width", "height", "color-standard", NULL };
    char buf[1024], *s, *e; int seen[12] = { 0 };
    snprintf(buf, sizeof buf, "%s", value);
    *codecs = *width = *height = *fps = -1; *skipped = 0;
    for (s = buf; s; s = e) {
        char *tok[3]; int nt = 0, k, num; char *q;
        e = strchr(s, ';'); if (e) *e++ = 0;
        q = trim_st(s);
        for (k = 0; k < 3; k++) tok[k] = NULL;
        while (*q) {
            while (is_space_tab(*q)) q++;
            if (!*q) break;
            if (nt < 3) tok[nt] = q;
            nt++;
            while (*q && !is_space_tab(*q)) q++;
            if (*q) *q++ = 0;
        }
        if (!nt) { if (e) (*skipped)++; continue; }
        num = nt == 2 ? dec_or_null(tok[1]) : -1;
        for (k = 0; known[k] && strcmp(known[k], tok[0]); k++) ;
        if (!known[k] || num < 0 || seen[k]) {
            if (strcmp(tok[0], "gop") && strcmp(tok[0], "bitrate")) (*skipped)++;
            continue;
        }
        seen[k] = 1;
        if (k == 0) *codecs = num; else if (k == 1) *fps = num; else if (k == 9) *width = num; else if (k == 10) *height = num;
    }
}

/* select(): -2 rejected (another codec / empty), 0 ok */
static int caps_select(const hs_config *c, const hs_param *f, int n, int *has, int *w, int *h, int *fps,
                       void (*note)(void *, const char *), void *ctx)
{
    const char *v; int codecs, width, height, rate, skipped;
    if (!n) return -2;
    if ((v = param(f, n, "his_version")) && strcmp(v, "1.1") && strcmp(v, "1.0") && strcmp(v, "1"))
        notef(note, ctx, "phone's projection version \"%.40s\" (we declare 1.1)", v);
    if ((v = param(f, n, "his_audio_codecs")) && strcasecmp(v, "none"))
        notef(note, ctx, "phone selected audio \"%.80s\" on the projection channel (not declared, ignored)", v);
    if ((v = param(f, n, "his_uibc_capability")) && strcasecmp(v, "none")) {
        if (c->touch || c->keys || c->text) notef(note, ctx, "phone selected input \"%.160s\"", v);
        else notef(note, ctx, "phone selected input \"%.120s\" (none declared, ignored)", v);
    } else if (c->touch || c->keys || c->text) notef(note, ctx, "phone selected no input (%s)", v ? v : "not named");
    if ((v = param(f, n, "his_media_capability")) && *v && strcasecmp(v, "none"))
        notef(note, ctx, "phone selected extended media \"%.80s\" (ignored)", v);
    if ((v = param(f, n, "his_vtp"))) notef(note, ctx, "phone selected VTP \"%.80s\" (not supported, video over TCP)", v);
    if ((v = param(f, n, "his_feature")) && strcmp(v, "input_feature_set=;")) notef(note, ctx, "phone selected feature \"%.80s\"", v);
    if ((v = param(f, n, "his_device_type"))) notef(note, ctx, "phone's device type selection: %.120s", v);
    if (!(v = param(f, n, "his_video_formats"))) return 0;
    video_fields(v, &codecs, &width, &height, &rate, &skipped);
    if (skipped) notef(note, ctx, "unreadable or unused video format items skipped: %.160s", v);
    if (codecs < 0) notef(note, ctx, "the video format names no codec: taking H.264");
    if (codecs >= 0 && codecs != 1) return -2;
    if (width <= 0 || height <= 0) {
        notef(note, ctx, "no valid size in the video format: taking the declared %dx%d", c->video_w, c->video_h);
        width = c->video_w; height = c->video_h;
    }
    if (rate <= 0) { notef(note, ctx, "no valid fps in the video format: taking the declared %d", c->fps); rate = c->fps; }
    if (width > c->video_w || height > c->video_h || rate > c->fps)
        notef(note, ctx, "phone chose %dx%d@%d, more than the declared %dx%d@%d: taking it", width, height, rate,
              c->video_w, c->video_h, c->fps);
    *has = 1; *w = width; *h = height; *fps = rate;
    return 0;
}

int hs_caps_select(const hs_config *c, const uint8_t *body, size_t n, int *has, int *w, int *h, int *fps,
                   void (*note)(void *, const char *), void *ctx)
{
    static hs_param f[MAX_PARAMS]; int k = parameters(body, n, f, MAX_PARAMS, NULL, 0);
    *has = 0;
    if (k < 0) return -1;
    if (param(f, k, TRIGGER)) return 1;
    return caps_select(c, f, k, has, w, h, fps, note, ctx);
}

int hs_parse_transport(const char *v, int *server, int *remote)
{
    char buf[512], *s, *e, seen[4] = { 0 }; int vals[4] = { 0, -1, 0, 0 }, first = 1;
    static const char *names[] = { "server_port", "remotectl_port", "rtcp_port", "client_port" };
    if (strlen(v) >= sizeof buf) return -1;
    strcpy(buf, v);
    for (s = buf; s; s = e) {
        char *eq; int k;
        e = strchr(s, ';'); if (e) *e++ = 0;
        if (first) { first = 0; if (strcmp(s, "RTP/AVP/UDP") && strcmp(s, "RTP/AVP/TCP")) return -1; continue; }
        if (!strcmp(s, "unicast")) continue;
        eq = strchr(s, '=');
        if (!eq) return -1;
        *eq = 0;
        for (k = 0; k < 4 && strcmp(names[k], s); k++) ;
        if (k == 4 || seen[k]) return -1;
        seen[k] = 1;
        if (!strcmp(eq + 1, "-1") && (k == 1 || k == 2)) vals[k] = -1;
        else { long long p = decimal(eq + 1, 5); if (p < 0 || p > 65535) return -1; vals[k] = (int)p; }
    }
    if (vals[0] < 1 || vals[0] > 65535) return -1;
    if (vals[1] != -1 && (vals[1] < 1 || vals[1] > 65535)) return -1;
    *server = vals[0]; *remote = vals[1];
    return 0;
}

/* ---- the session -------------------------------------------------------------------- */
enum { K_ANNOUNCE = 1, K_OPTIONS, K_SETUP, K_PLAY };
enum { O_SEND, O_CONNECT, O_NEGOTIATED, O_PLAY, O_ENDED };

struct hs_out {
    int kind, ch, a, b, c;
    uint8_t *data; size_t len;
    struct hs_out *next;
};

static void q_add(hs_out **q, int kind, int ch, int a, int b, int c, const uint8_t *d, size_t n)
{
    hs_out *o = calloc(1, sizeof *o), **t = q;
    if (!o) return;
    o->kind = kind; o->ch = ch; o->a = a; o->b = b; o->c = c;
    if (n) { o->data = malloc(n); if (o->data) { memcpy(o->data, d, n); o->len = n; } }
    while (*t) t = &(*t)->next;
    *t = o;
}

static void q_free(hs_out **q)
{
    while (*q) { hs_out *o = *q; *q = o->next; free(o->data); free(o); }
}

static void q_flush(hs_session *s, hs_out **q)
{
    while (*q) {
        hs_out *o = *q; *q = o->next;
        switch (o->kind) {
        case O_SEND: if (s->io.send) s->io.send(s->io.ctx, o->ch, o->data, o->len); break;
        case O_CONNECT: if (s->io.connect) s->io.connect(s->io.ctx, o->ch, o->a); break;
        case O_NEGOTIATED: if (s->io.negotiated) s->io.negotiated(s->io.ctx, o->a, o->b, o->c); break;
        case O_PLAY: if (s->io.play_accepted) s->io.play_accepted(s->io.ctx); break;
        case O_ENDED: if (s->io.ended) s->io.ended(s->io.ctx, o->a); break;
        }
        free(o->data); free(o);
    }
}

static void s_note(void *ctx, const char *t) { hs_session *s = ctx; if (s->io.note) s->io.note(s->io.ctx, t); }

static void snote(hs_session *s, const char *fmt, ...)
{
    char t[600]; va_list ap;
    va_start(ap, fmt); vsnprintf(t, sizeof t, fmt, ap); va_end(ap);
    s_note(s, t);
}

static int fail(hs_session *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vsnprintf(s->err, sizeof s->err, fmt, ap); va_end(ap);
    return -1;
}

static void send_control(hs_session *s, const char *text)
{
    size_t n = strlen(text), len = s->crypto_ready ? n + 16 : n;
    uint8_t *f = malloc(4 + len);
    if (!f) return;
    f[0] = (uint8_t)(len >> 24); f[1] = (uint8_t)(len >> 16); f[2] = (uint8_t)(len >> 8); f[3] = (uint8_t)len;
    if (s->crypto_ready) {
        if (s->rnd(s->rctx, f + 4, 16)) memset(f + 4, 0, 16);
        hc_aes_ctr(s->key, f + 4, (const uint8_t *)text, n, f + 20);
    } else memcpy(f + 4, text, n);
    q_add(&s->queue, O_SEND, HS_CH_CONTROL, 0, 0, 0, f, 4 + len);
    free(f);
}

static void pend(hs_session *s, long cseq, int kind)
{
    if (s->npending < 16) { s->pending[s->npending].cseq = cseq; s->pending[s->npending].kind = kind; s->npending++; }
}

static int unpend(hs_session *s, long cseq)
{
    int i, k;
    for (i = 0; i < s->npending; i++) if (s->pending[i].cseq == cseq) {
        k = s->pending[i].kind;
        s->pending[i] = s->pending[--s->npending];
        return k;
    }
    return 0;
}

static int pending_kind(hs_session *s, int kind) { int i; for (i = 0; i < s->npending; i++) if (s->pending[i].kind == kind) return 1; return 0; }

static void ok(hs_session *s, long cseq, time_t now, int with_public)
{
    char d[40], t[256];
    hs_date(now, d);
    snprintf(t, sizeof t, "RTSP/1.0 200 OK\r\nDate: %s\r\nCseq: %ld\r\n%s\r\n", d, cseq,
             with_public ? "Public: hisight1.1, GET_PARAMETER, SET_PARAMETER\r\n" : "");
    send_control(s, t);
}

static void terminate(hs_session *s, int reason, int teardown)
{
    if (s->ended) return;
    s->ended = 1;
    if (teardown && s->crypto_ready && !s->control_eof) {
        char t[64];
        snprintf(t, sizeof t, "TEARDOWN  RTSP/1.0\r\nCSeq: %ld\r\n\r\n", ++s->last_cseq);
        send_control(s, t);
    }
    s->end_reason = reason;
    q_add(&s->queue, O_ENDED, 0, reason, 0, 0, NULL, 0);
}

int hs_init(hs_session *s, const hs_config *c, const uint8_t key[16], hs_random rnd, void *rctx, const hs_io *io)
{
    memset(s, 0, sizeof *s);
    s->cfg = *c; memcpy(s->key, key, 16); s->rnd = rnd; s->rctx = rctx;
    if (io) s->io = *io;
    s->remote_port = -1;
    s->cap = 65004 + 4096;
    s->buf = malloc(s->cap);
    return s->buf ? 0 : -1;
}

void hs_free(hs_session *s)
{
    q_free(&s->queue); q_free(&s->carry);
    free(s->buf); s->buf = NULL;
    hc_wipe(s->key, sizeof s->key);
}

int hs_start(hs_session *s)
{
    if (s->started) return -1;
    s->started = 1;
    if (s->ended) return 0;
    s->last_cseq = 1;
    pend(s, 1, K_ANNOUNCE);
    send_control(s, "ANNOUNCE * RTSP/1.0\r\nCSeq: 1\r\nContent-Type: text/parameters\r\nContent-Length: 55\r\n\r\n"
                    "encrypt_description: encrypt_list=aes128ctr;version=1\r\n");
    q_flush(s, &s->queue);
    return 0;
}

static int require_ready(hs_session *s, const hs_msg *m, const char *method)
{
    const char *ct = hs_header(m, "content-type");
    if (!s->crypto_ready) return fail(s, "capability request before the encryption choice");
    if (!s->options_received && !s->options_skip_noted) {
        s->options_skip_noted = 1;
        snote(s, "phone sent no OPTIONS, went straight to %s: answering", method);
    }
    if (m->body_len && (!ct || strcasecmp(ct, "text/parameters")) && !s->content_type_noted) {
        s->content_type_noted = 1;
        snote(s, "phone's capability body is not text/parameters: reading it as parameters anyway");
    }
    return 0;
}

static void unquote(char *v)
{
    size_t n = strlen(v);
    if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) { memmove(v, v + 1, n - 2); v[n - 2] = 0; }
}

static int handle_announce(hs_session *s, const hs_msg *m, time_t now)
{
    char text[2048], line[2048] = "", list[256] = "", ver[64] = ""; size_t i; int have_list = 0, have_ver = 0, found = 0;
    char *p, *e, joined[2048] = "";
    if (s->crypto_ready) return fail(s, "ANNOUNCE repeated");
    for (i = 0; i < m->body_len; i++) if (m->body[i] >= 0x80) return fail(s, "encryption choice with non-ASCII bytes");
    if (m->body_len >= sizeof text) return fail(s, "encryption choice too long");
    memcpy(text, m->body, m->body_len); text[m->body_len] = 0;
    {   /* lines split on LF, CR stripped, trimmed, empty ones dropped */
        char work[2048]; snprintf(work, sizeof work, "%s", text);
        for (p = work; p; p = e) {
            char *t, *colon; size_t l;
            e = strchr(p, '\n'); if (e) *e++ = 0;
            l = strlen(p); if (l && p[l - 1] == '\r') p[--l] = 0;
            t = trim_st(p);
            if (!*t) continue;
            if (strlen(joined) + strlen(t) + 2 < sizeof joined) { if (joined[0]) strcat(joined, ";"); strcat(joined, t); }
            colon = strchr(t, ':');
            if (!found && colon) {
                char nm[256]; size_t nl = (size_t)(colon - t);
                if (nl < sizeof nm) {
                    memcpy(nm, t, nl); nm[nl] = 0;
                    { char *tn = trim_st(nm); lower(tn); if (!strcmp(tn, "encrypt_description")) { found = 1; snprintf(line, sizeof line, "%s", colon + 1); } }
                }
            }
        }
    }
    if (!found) {
        const char *hv = hs_header(m, "encrypt_description");
        snprintf(line, sizeof line, "%s", hv ? hv : joined);
    }
    for (p = line; p; p = e) {
        char *eq, *nm, *v;
        e = strchr(p, ';'); if (e) *e++ = 0;
        eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0; nm = trim_st(p); lower(nm); v = trim_st(eq + 1); unquote(v);
        if (!strcmp(nm, "encrypt_list") && !have_list) { have_list = 1; snprintf(list, sizeof list, "%s", v); }
        if (!strcmp(nm, "version") && !have_ver) { have_ver = 1; snprintf(ver, sizeof ver, "%s", v); }
    }
    {
        int aes = 0; char work[256]; snprintf(work, sizeof work, "%s", list);
        for (p = work; p; p = e) {
            char *t; e = strpbrk(p, ", "); if (e) *e++ = 0;
            t = trim_st(p); lower(t);
            if (!strcmp(t, "aes128ctr")) aes = 1;
        }
        if (!aes) return fail(s, "no aes128ctr in the encryption choice");
    }
    if (have_ver && strcmp(ver, "1") && strcmp(ver, "1.0")) return fail(s, "encryption version %.20s (only 1)", ver);
    if (strcmp(text, "encrypt_description: encrypt_list=aes128ctr;version=1\r\n"))
        snote(s, "phone's encryption choice is not the standard line, accepted: %.160s", text);
    ok(s, m->cseq, now, 0);
    s->crypto_ready = 1;
    return 0;
}

static void handle_options(hs_session *s, const hs_msg *m, time_t now)
{
    char d[40], t[160];
    if (!s->crypto_ready || m->body_len || s->options_received) {
        snote(s, "phone's OPTIONS before encryption, with a body or repeated: answering 200");
        ok(s, m->cseq, now, 1);
        if (s->options_received || !s->crypto_ready) return;
    } else ok(s, m->cseq, now, 1);
    hs_date(now, d);
    snprintf(t, sizeof t, "OPTIONS * RTSP/1.0\r\nDate: %s\r\nCseq: %ld\r\nRequire: hisight1.1\r\n\r\n", d, ++s->last_cseq);
    send_control(s, t);
    pend(s, s->last_cseq, K_OPTIONS);
    s->options_received = 1;
}

static int handle_get(hs_session *s, const hs_msg *m)
{
    static char body[8192], t[8400];
    if (require_ready(s, m, "GET_PARAMETER")) return -1;
    if (hs_caps_response(&s->cfg, m->body, m->body_len, body, sizeof body)) return fail(s, "malformed capability query");
    s->gets++;
    if (!m->body_len) s->keepalives++;
    else snote(s, "capability query answered: %.300s", body);
    if (!body[0]) snprintf(t, sizeof t, "RTSP/1.0 200 OK\r\nCseq: %ld\r\n\r\n", m->cseq);
    else snprintf(t, sizeof t, "RTSP/1.0 200 OK\r\nCseq: %ld\r\nContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s",
                  m->cseq, strlen(body), body);
    send_control(s, t);
    return 0;
}

static int handle_set(hs_session *s, const hs_msg *m, time_t now)
{
    static hs_param f[MAX_PARAMS]; char unknown[400], t[160]; int n; const char *trig;
    n = parameters(m->body, m->body_len, f, MAX_PARAMS, unknown, sizeof unknown);
    if (n < 0) return fail(s, "malformed parameter message");
    s->sets++;
    if (unknown[0]) snote(s, "unknown parameters skipped: %.200s", unknown);
    trig = param(f, n, TRIGGER);
    if (trig && !strcmp(trig, "TEARDOWN")) {
        const char *ct = hs_header(m, "content-type");
        if (!s->crypto_ready) return fail(s, "TEARDOWN trigger before encryption");
        if (!ct || strcasecmp(ct, "text/parameters") || n != 1) snote(s, "phone's TEARDOWN trigger is not a lone text/parameters body");
        snote(s, "phone ends the projection (TEARDOWN trigger)");
        ok(s, m->cseq, now, 0);
        terminate(s, HS_END_PEER_TEARDOWN, 1);
        return 0;
    }
    if (require_ready(s, m, "SET_PARAMETER")) return -1;
    if (!trig) {
        int has = 0, w, h, fps, r;
        if (s->setup_set || pending_kind(s, K_SETUP)) {
            snote(s, "capability selection after SETUP: not renegotiated, 200");
            ok(s, m->cseq, now, 0);
            return 0;
        }
        if (!n) { snote(s, "no known capability parameters in the phone's message: 200"); ok(s, m->cseq, now, 0); return 0; }
        snote(s, "phone's capability selection: %.*s", (int)(m->body_len > 1200 ? 1200 : m->body_len), (const char *)m->body);
        r = caps_select(&s->cfg, f, n, &has, &w, &h, &fps, s_note, s);
        if (r == -2) return fail(s, "phone selected a video codec other than H.264");
        if (has) { s->sel_set = 1; s->sel_w = w; s->sel_h = h; s->sel_fps = fps; }
        ok(s, m->cseq, now, 0);
        return 0;
    }
    s->triggers++;
    if (strcmp(trig, "SETUP")) {
        snote(s, "phone sent trigger %.40s: 200, nothing done", trig);
        ok(s, m->cseq, now, 0);
        return 0;
    }
    if (s->setup_set || pending_kind(s, K_SETUP)) return fail(s, "repeated SETUP trigger");
    if (!s->sel_set) {
        s->sel_set = 1; s->sel_w = s->cfg.video_w; s->sel_h = s->cfg.video_h; s->sel_fps = s->cfg.fps;
        snote(s, "no video selection before SETUP: taking the declared %dx%d@%d", s->sel_w, s->sel_h, s->sel_fps);
    }
    ok(s, m->cseq, now, 0);
    snprintf(t, sizeof t, "SETUP * RTSP/1.0\r\nCSeq: %ld\r\nTransport: RTP/AVP/UDP;unicast;client_port=0\r\n\r\n", ++s->last_cseq);
    send_control(s, t);
    pend(s, s->last_cseq, K_SETUP);
    return 0;
}

static int handle_setup_answer(hs_session *s, const hs_msg *m)
{
    const char *tr = hs_header(m, "transport"); int server, remote;
    if (hs_parse_transport(tr ? tr : "", &server, &remote)) return fail(s, "bad Transport in the SETUP answer: %.120s", tr ? tr : "");
    if (!s->sel_set) return fail(s, "no video selection before SETUP");
    s->setup_set = 1; s->video_port = server; s->remote_port = remote;
    snote(s, "SETUP answered: Transport %.160s", tr);
    q_add(&s->queue, O_NEGOTIATED, 0, s->sel_w, s->sel_h, s->sel_fps, NULL, 0);
    q_add(&s->queue, O_CONNECT, HS_CH_VIDEO, server, 0, 0, NULL, 0);
    if (remote != -1) q_add(&s->queue, O_CONNECT, HS_CH_REMOTE, remote, 0, 0, NULL, 0);
    return 0;
}

static void maybe_play(hs_session *s)
{
    char t[160];
    if (!s->setup_set) return;
    if (!s->video_connected || !(s->remote_port == -1 || s->remote_connected) || s->play_requested || s->control_eof) return;
    s->play_requested = 1;
    snprintf(t, sizeof t, "PLAY * RTSP/1.0\r\nCSeq: %ld\r\nTransport: RTP/AVP/UDP;unicast;client_port=-1\r\n\r\n", ++s->last_cseq);
    pend(s, s->last_cseq, K_PLAY);
    send_control(s, t);
}

static int handle(hs_session *s, const hs_msg *m, time_t now)
{
    char meth[64];
    if (starts(m->first, "RTSP/1.0 ")) {
        int k;
        if (strcmp(m->first, "RTSP/1.0 200 OK") || m->body_len) return fail(s, "phone's answer is not an empty 200: %.80s", m->first);
        if (!(k = unpend(s, m->cseq))) return fail(s, "phone's answer CSeq %ld matches no request", m->cseq);
        if (k == K_SETUP) return handle_setup_answer(s, m);
        if (k == K_PLAY) q_add(&s->queue, O_PLAY, 0, 0, 0, 0, NULL, 0);
        return 0;
    }
    if (hs_request_method(m->first, meth, sizeof meth)) return fail(s, "bad request line: %.80s", m->first);
    if (!strcmp(meth, "ANNOUNCE")) return handle_announce(s, m, now);
    if (!strcmp(meth, "OPTIONS")) { handle_options(s, m, now); return 0; }
    if (!strcmp(meth, "GET_PARAMETER")) return handle_get(s, m);
    if (!strcmp(meth, "SET_PARAMETER")) return handle_set(s, m, now);
    return fail(s, "request %.40s not implemented", meth);
}

int hs_feed_control(hs_session *s, const uint8_t *p, size_t n, time_t now)
{
    static uint8_t plain[65004];
    if (!s->started) return fail(s, "not started");
    if (s->ended || s->failed) return 0;
    if (s->have + n > s->cap) {
        size_t nc = s->have + n; uint8_t *nb = realloc(s->buf, nc);
        if (!nb) { s->failed = 1; return fail(s, "out of memory"); }
        s->buf = nb; s->cap = nc;
    }
    memcpy(s->buf + s->have, p, n); s->have += n;
    while (!s->ended && s->have >= 4) {
        uint32_t len = (uint32_t)s->buf[0] << 24 | (uint32_t)s->buf[1] << 16 | (uint32_t)s->buf[2] << 8 | s->buf[3];
        const uint8_t *msg; size_t mlen; hs_msg m; char perr[160];
        if (len < 1 || len > 65000) { fail(s, "control frame length %u not in 1..65000", len); goto bad; }
        if (s->have < 4 + len) break;
        if (s->crypto_ready) {
            if (len < 16) { fail(s, "encrypted unit shorter than its IV"); goto bad; }
            hc_aes_ctr(s->key, s->buf + 4, s->buf + 20, len - 16, plain);
            msg = plain; mlen = len - 16;
        } else { memcpy(plain, s->buf + 4, len); msg = plain; mlen = len; }
        memmove(s->buf, s->buf + 4 + len, s->have - 4 - len);
        s->have -= 4 + len;
        if (hs_parse(msg, mlen, &m, perr, sizeof perr)) { fail(s, "malformed control message: %s", perr); goto bad; }
        if (handle(s, &m, now)) goto bad;
    }
    q_flush(s, &s->queue);
    return 0;
bad:
    s->failed = 1;
    {   /* outputs produced before the error in this call go out at shutdown, in order */
        hs_out **t = &s->carry;
        while (*t) t = &(*t)->next;
        *t = s->queue; s->queue = NULL;
    }
    return -1;
}

int hs_control_closed(hs_session *s)
{
    if (s->ended) return 0;
    if (s->have && !s->failed) { s->failed = 1; return fail(s, "control connection closed in the middle of a frame"); }
    s->control_eof = 1;
    q_flush(s, &s->carry);
    terminate(s, HS_END_CONTROL_CLOSED, 0);
    q_flush(s, &s->queue);
    return 0;
}

int hs_video_connected(hs_session *s)
{
    if (s->ended || s->failed) return 0;
    if (!s->setup_set || s->video_connected) return -1;
    s->video_connected = 1;
    maybe_play(s);
    q_flush(s, &s->queue);
    return 0;
}

int hs_remote_connected(hs_session *s)
{
    if (s->ended || s->failed) return 0;
    if (!s->setup_set || s->remote_port == -1 || s->remote_connected) return -1;
    s->remote_connected = 1;
    maybe_play(s);
    q_flush(s, &s->queue);
    return 0;
}

void hs_video_closed(hs_session *s)
{
    if (s->ended) return;
    q_flush(s, &s->carry);
    terminate(s, HS_END_VIDEO_CLOSED, 1);
    q_flush(s, &s->queue);
}

void hs_remote_closed(hs_session *s)
{
    if (s->ended) return;
    q_flush(s, &s->carry);
    terminate(s, HS_END_REMOTE_CLOSED, 1);
    q_flush(s, &s->queue);
}

void hs_shutdown(hs_session *s)
{
    q_flush(s, &s->carry);
    terminate(s, HS_END_LOCAL_SHUTDOWN, 1);
    q_flush(s, &s->queue);
}

/* ---- video -------------------------------------------------------------------------- */
#define V_LENGTH 0
#define V_FIXED 1
#define V_SKIP_CSRC 2
#define V_EXT_HEADER 3
#define V_SKIP_EXT 4
#define V_PAYLOAD 5
#define V_MAX (10u * 1024 * 1024)
#define V_LAST_SEQ 64999          /* the sequence wraps after 64999, not 65535 */
#define V_SEQ_COUNT 65000

void hs_video_init(hs_video *v, const uint8_t key[16], void (*frame)(void *, const hs_frame *), void *ctx)
{
    memset(v, 0, sizeof *v);
    memcpy(v->key, key, 16); v->frame = frame; v->ctx = ctx;
    v->last_seq = -1;
}

void hs_video_free(hs_video *v)
{
    free(v->pes); free(v->es); v->pes = v->es = NULL;
    hc_wipe(v->key, sizeof v->key);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int be16(const uint8_t *p) { return p[0] << 8 | p[1]; }

static int vfail(hs_video *v, const char *t) { snprintf(v->err, sizeof v->err, "%s", t); v->failed = 1; return -1; }

static int grow(uint8_t **b, size_t *cap, size_t keep, size_t need)
{
    size_t c = *cap ? *cap : 256 * 1024; uint8_t *nb;
    if (need <= *cap) return 0;
    while (c < need) c = c * 2 > V_MAX ? V_MAX : c * 2;
    if (c < need) return -1;
    nb = malloc(c);
    if (!nb) return -1;
    if (keep) memcpy(nb, *b, keep);
    free(*b); *b = nb; *cap = c;
    return 0;
}

static int fill(hs_video *v, const uint8_t *p, size_t *pos, size_t to, int size)
{
    size_t k = (size_t)(size - v->head_fill); if (k > to - *pos) k = to - *pos;
    memcpy(v->head + v->head_fill, p + *pos, k);
    v->head_fill += (int)k; *pos += k;
    return v->head_fill == size;
}

static int looks_like_pes_start(hs_video *v)
{
    const uint8_t *p = v->pes;
    return v->pes_len >= 14 && !p[0] && !p[1] && p[2] == 1 && p[6] == 0x84 && (p[7] & 0x80);
}

static int deliver(hs_video *v)
{
    const uint8_t *p = v->pes; size_t n = v->pes_len, es_off = 14, cs, el; int declared, flags, hd; hs_frame f;
    if (n < 14 || p[0] || p[1] || p[2] != 1) return vfail(v, "PES header truncated or bad start code");
    declared = be16(p + 4);
    if (declared && (size_t)declared + 6 != n) return vfail(v, "PES length differs from its header");
    flags = p[7];
    if (p[6] != 0x84 || !(flags & 0x80)) return vfail(v, "PES flags are not 0x84 or no PTS");
    f.pts90k = (uint32_t)(((uint64_t)(p[9] & 0x06) << 29) | ((uint64_t)p[10] << 22) | ((uint64_t)(p[11] & 0xfe) << 14) |
                          ((uint64_t)p[12] << 7) | ((uint64_t)(p[13] & 0xfe) >> 1));
    hd = p[8];
    if ((flags & 1) && hd > 0) {
        if (hd == 1 || n <= 14 || p[14] != 0x8e) return vfail(v, "PES extension length or 0x8e marker wrong");
        es_off = 15 + (size_t)hd;
    }
    if (es_off + 16 >= n) return vfail(v, "PES without a full IV or with an empty ES");
    cs = es_off + 16; el = n - cs;
    if (grow(&v->es, &v->es_cap, 0, el)) return vfail(v, "out of memory");
    hc_aes_ctr(v->key, p + es_off, p + cs, el, v->es);
    f.es = v->es; f.len = el; f.rtp_ts = v->ts; f.first_seq = v->pes_first_seq; f.last_seq = v->seq;
    f.gap = v->gap_jumps;
    v->gap_jumps = 0; v->pes_len = 0; v->pes_packets = 0;
    v->frames++;
    if (v->frame) v->frame(v->ctx, &f);
    return 0;
}

static int begin_payload(hs_video *v)
{
    size_t plen = v->packet_len - v->header_len;
    if (v->last_seq >= 0) {
        int expected = v->last_seq == V_LAST_SEQ ? 0 : v->last_seq + 1;
        if (v->seq != expected) {
            int ahead = v->seq <= V_LAST_SEQ ? ((v->seq - expected) % V_SEQ_COUNT + V_SEQ_COUNT) % V_SEQ_COUNT : -1;
            v->gaps++;
            if (ahead >= 1 && ahead < V_SEQ_COUNT / 2) v->lost += ahead;
            v->gap_jumps++;
            if (v->pes_packets) v->discarded += v->pes_packets;
            v->pes_len = 0; v->pes_packets = 0; v->resync = 1;
        }
    }
    if (v->have_ssrc && v->ssrc != v->stream_ssrc) return vfail(v, "RTP SSRC changed in the connection");
    if (v->pes_len && v->ts != v->pes_ts) return vfail(v, "RTP timestamp changed inside one PES");
    if (v->pes_len + plen > V_MAX) return vfail(v, "unfinished PES over 10 MiB");
    if (!v->pes_len) { v->pes_first_seq = v->seq; v->pes_ts = v->ts; }
    v->last_seq = v->seq; v->stream_ssrc = v->ssrc; v->have_ssrc = 1;
    if (grow(&v->pes, &v->pes_cap, v->pes_len, v->pes_len + plen)) return vfail(v, "out of memory");
    v->payload_left = (uint32_t)plen;
    v->state = V_PAYLOAD;
    return 0;
}

static int fixed_header(hs_video *v)
{
    int b0 = v->head[0], b1 = v->head[1];
    if (b0 >> 6 != 2) return vfail(v, "RTP version is not 2");
    if (b0 & 0x20) return vfail(v, "RTP padding not implemented");
    if ((b1 & 0x7f) != 96) return vfail(v, "RTP payload type is not 96");
    v->ext = (b0 & 0x10) != 0; v->csrc = b0 & 0x0f; v->marker = (b1 & 0x80) != 0;
    v->seq = be16(v->head + 2); v->ts = be32(v->head + 4); v->ssrc = be32(v->head + 8);
    v->header_len = 12 + 4 * (uint32_t)v->csrc;
    if (v->header_len >= v->packet_len) return vfail(v, "RTP CSRC list truncated or no payload");
    if (v->ext && v->header_len + 4 >= v->packet_len) return vfail(v, "RTP extension header truncated");
    v->skip = 4 * (uint32_t)v->csrc;
    if (v->skip) v->state = V_SKIP_CSRC;
    else if (v->ext) v->state = V_EXT_HEADER;
    else return begin_payload(v);
    return 0;
}

int hs_video_feed(hs_video *v, const uint8_t *p, size_t n)
{
    size_t pos = 0;
    if (v->failed) return -1;
    v->bytes += (long long)n;
    while (pos < n) {
        switch (v->state) {
        case V_LENGTH:
            if (fill(v, p, &pos, n, 4)) {
                uint32_t len = be32(v->head);
                v->head_fill = 0;
                if (len < 1 || len > V_MAX) return vfail(v, "RTP packet length not in 1..10 MiB");
                if (len < 12) return vfail(v, "RTP packet shorter than 12 bytes");
                v->packet_len = len; v->state = V_FIXED;
            }
            break;
        case V_FIXED:
            if (fill(v, p, &pos, n, 12)) { v->head_fill = 0; if (fixed_header(v)) return -1; }
            break;
        case V_SKIP_CSRC: case V_SKIP_EXT: {
            size_t k = v->skip; if (k > n - pos) k = n - pos;
            pos += k; v->skip -= (uint32_t)k;
            if (!v->skip) {
                if (v->state == V_SKIP_CSRC && v->ext) v->state = V_EXT_HEADER;
                else if (begin_payload(v)) return -1;
            }
            break;
        }
        case V_EXT_HEADER:
            if (fill(v, p, &pos, n, 4)) {
                int profile = be16(v->head), elen = be16(v->head + 2);
                v->head_fill = 0;
                /* the extension length counts bytes (not words); the profile's low bit must be 1 */
                if (!(profile & 1)) return vfail(v, "RTP extension profile low bit is not 1");
                v->header_len += 4 + (uint32_t)elen;
                if (v->header_len >= v->packet_len) return vfail(v, "RTP extension truncated or no payload");
                v->skip = (uint32_t)elen;
                if (v->skip) v->state = V_SKIP_EXT;
                else if (begin_payload(v)) return -1;
            }
            break;
        case V_PAYLOAD: {
            size_t k = v->payload_left; if (k > n - pos) k = n - pos;
            memcpy(v->pes + v->pes_len, p + pos, k);
            v->pes_len += k; pos += k; v->payload_left -= (uint32_t)k;
            if (!v->payload_left) {
                v->packets++;
                v->state = V_LENGTH;
                if (v->resync && !v->pes_packets && !looks_like_pes_start(v)) {
                    v->discarded++; v->pes_len = 0;   /* in the middle of a frame after a gap */
                } else {
                    v->resync = 0; v->pes_packets++;
                    if (v->marker && deliver(v)) return -1;
                }
            }
            break;
        }
        }
    }
    return 0;
}

int hs_video_finish(hs_video *v)
{
    if (v->failed) return -1;
    if (v->state != V_LENGTH || v->head_fill) return vfail(v, "half an RTP packet left at the end");
    if (v->pes_len) return vfail(v, "PES without its final marker at the end");
    return 0;
}

int hs_nal_types(const uint8_t *d, size_t n, int *types, int max)
{
    size_t i = 0; int k = 0;
    while (i + 2 < n) {
        if (!d[i] && !d[i + 1]) {
            size_t sce = 0;
            if (i + 3 < n && !d[i + 2] && d[i + 3] == 1) sce = i + 4;
            else if (d[i + 2] == 1) sce = i + 3;
            if (sce) {
                if (sce < n) { if (k < max) types[k] = d[sce] & 0x1f; k++; }
                i = sce;
                continue;
            }
        }
        i++;
    }
    return k;
}

/* ---- input (probe 11): one key event on the input connection ----------------------------- */
int hs_uibc_key(const uint8_t key[16], const uint8_t iv[16], int down, int code, uint32_t meta,
                uint8_t out[HS_KEY_PACKET])
{
    uint8_t plain[18];
    if (code < 0 || code > 65535) return -1;
    memset(plain, 0xff, 6);                                   /* FF x6 before the body */
    plain[6] = down ? 3 : 4;                                  /* action: key down / key up */
    plain[7] = 0; plain[8] = 9;                               /* BE16 body length - 3 */
    plain[9] = 0;
    plain[10] = (uint8_t)(code >> 8); plain[11] = (uint8_t)code;
    plain[12] = 0; plain[13] = 0;
    plain[14] = (uint8_t)(meta >> 24); plain[15] = (uint8_t)(meta >> 16); plain[16] = (uint8_t)(meta >> 8); plain[17] = (uint8_t)meta;
    out[0] = 0; out[1] = 0;                                   /* GENERIC */
    out[2] = 0; out[3] = HS_KEY_PACKET;                       /* BE16 total length */
    memcpy(out + 4, iv, 16);
    hc_aes_ctr(key, iv, plain, sizeof plain, out + 20);
    return HS_KEY_PACKET;
}
