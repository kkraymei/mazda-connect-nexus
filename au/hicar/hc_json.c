/* SPDX-License-Identifier: AGPL-3.0-or-later
 * See hc_json.h. */
#include "hc_json.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct { const char *p, *end; int depth; } rd;

static void ws(rd *r) { while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) r->p++; }

static hj *node(hj_type t)
{
    hj *v = calloc(1, sizeof *v);
    if (v) v->t = t;
    return v;
}

void hj_free(hj *v)
{
    while (v) {
        hj *n = v->next;
        hj_free(v->child);
        free(v->s); free(v->key); free(v);
        v = n;
    }
}

static int hexd(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int u4(rd *r, unsigned *u)
{
    int i, d; *u = 0;
    if (r->end - r->p < 4) return -1;
    for (i = 0; i < 4; i++) { if ((d = hexd(r->p[i])) < 0) return -1; *u = *u << 4 | (unsigned)d; }
    r->p += 4;
    return 0;
}

/* r->p at the opening quote; returns a malloc'd NUL-terminated string. */
static char *str(rd *r, size_t *len)
{
    const char *s = ++r->p; size_t cap = 0, n = 0; char *o;
    while (r->p < r->end && *r->p != '"') { if (*r->p == '\\') r->p++; r->p++; cap++; }
    if (r->p >= r->end) return NULL;
    o = malloc(cap * 4 + 1);
    if (!o) return NULL;
    r->p = s;
    while (*r->p != '"') {
        unsigned char c = (unsigned char)*r->p++;
        if (c < 0x20) goto bad;
        if (c != '\\') { o[n++] = (char)c; continue; }
        c = (unsigned char)*r->p++;
        switch (c) {
        case '"': case '\\': case '/': o[n++] = (char)c; break;
        case 'b': o[n++] = '\b'; break;
        case 'f': o[n++] = '\f'; break;
        case 'n': o[n++] = '\n'; break;
        case 'r': o[n++] = '\r'; break;
        case 't': o[n++] = '\t'; break;
        case 'u': {
            unsigned u, lo;
            if (u4(r, &u)) goto bad;
            if (u >= 0xd800 && u < 0xdc00) {
                if (r->end - r->p < 6 || r->p[0] != '\\' || r->p[1] != 'u') goto bad;
                r->p += 2;
                if (u4(r, &lo) || lo < 0xdc00 || lo >= 0xe000) goto bad;
                u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
            } else if (u >= 0xdc00 && u < 0xe000) goto bad;
            if (u < 0x80) o[n++] = (char)u;
            else if (u < 0x800) { o[n++] = (char)(0xc0 | u >> 6); o[n++] = (char)(0x80 | (u & 63)); }
            else if (u < 0x10000) { o[n++] = (char)(0xe0 | u >> 12); o[n++] = (char)(0x80 | (u >> 6 & 63)); o[n++] = (char)(0x80 | (u & 63)); }
            else { o[n++] = (char)(0xf0 | u >> 18); o[n++] = (char)(0x80 | (u >> 12 & 63)); o[n++] = (char)(0x80 | (u >> 6 & 63)); o[n++] = (char)(0x80 | (u & 63)); }
            break;
        }
        default: goto bad;
        }
    }
    r->p++;
    o[n] = 0; *len = n;
    return o;
bad:
    free(o);
    return NULL;
}

static hj *value(rd *r);

static hj *number(rd *r)
{
    const char *s = r->p; char buf[64]; size_t k; int integral = 1; hj *v;
    if (r->p < r->end && *r->p == '-') r->p++;
    if (r->p >= r->end || !isdigit((unsigned char)*r->p)) return NULL;
    if (*r->p == '0') r->p++; else while (r->p < r->end && isdigit((unsigned char)*r->p)) r->p++;
    if (r->p < r->end && *r->p == '.') {
        integral = 0; r->p++;
        if (r->p >= r->end || !isdigit((unsigned char)*r->p)) return NULL;
        while (r->p < r->end && isdigit((unsigned char)*r->p)) r->p++;
    }
    if (r->p < r->end && (*r->p == 'e' || *r->p == 'E')) {
        integral = 0; r->p++;
        if (r->p < r->end && (*r->p == '+' || *r->p == '-')) r->p++;
        if (r->p >= r->end || !isdigit((unsigned char)*r->p)) return NULL;
        while (r->p < r->end && isdigit((unsigned char)*r->p)) r->p++;
    }
    k = (size_t)(r->p - s);
    if (k >= sizeof buf || !(v = node(HJ_NUM))) return NULL;
    memcpy(buf, s, k); buf[k] = 0;
    v->num = strtod(buf, NULL);
    if (integral && k <= 18) { v->integral = 1; v->ival = strtoll(buf, NULL, 10); }
    return v;
}

static int word(rd *r, const char *w)
{
    size_t n = strlen(w);
    if ((size_t)(r->end - r->p) < n || memcmp(r->p, w, n)) return -1;
    r->p += n;
    return 0;
}

static hj *value(rd *r)
{
    hj *v = NULL, **tail;
    ws(r);
    if (r->p >= r->end) return NULL;
    switch (*r->p) {
    case '{': case '[': {
        int obj = *r->p == '{';
        if (++r->depth > 32) return NULL;
        r->p++;
        if (!(v = node(obj ? HJ_OBJ : HJ_ARR))) return NULL;
        tail = &v->child;
        ws(r);
        if (r->p < r->end && *r->p == (obj ? '}' : ']')) { r->p++; r->depth--; return v; }
        for (;;) {
            char *key = NULL; size_t kl; hj *m;
            ws(r);
            if (obj) {
                if (r->p >= r->end || *r->p != '"' || !(key = str(r, &kl))) goto bad;
                ws(r);
                if (r->p >= r->end || *r->p != ':') { free(key); goto bad; }
                r->p++;
            }
            if (!(m = value(r))) { free(key); goto bad; }
            m->key = key; *tail = m; tail = &m->next;
            ws(r);
            if (r->p >= r->end) goto bad;
            if (*r->p == ',') { r->p++; continue; }
            if (*r->p == (obj ? '}' : ']')) { r->p++; r->depth--; return v; }
            goto bad;
        }
    }
    case '"': {
        size_t n;
        if (!(v = node(HJ_STR)) || !(v->s = str(r, &n))) goto bad;
        v->slen = n;
        return v;
    }
    case 't': if (word(r, "true")) return NULL; v = node(HJ_BOOL); if (v) v->b = 1; return v;
    case 'f': if (word(r, "false")) return NULL; return node(HJ_BOOL);
    case 'n': if (word(r, "null")) return NULL; return node(HJ_NULL);
    default: return number(r);
    }
bad:
    hj_free(v);
    return NULL;
}

hj *hj_parse(const char *text, size_t n)
{
    rd r = { text, text + n, 0 };
    hj *v = value(&r);
    if (!v) return NULL;
    ws(&r);
    if (r.p != r.end) { hj_free(v); return NULL; }
    return v;
}

hj *hj_get(const hj *obj, const char *key)
{
    hj *m;
    if (!obj || obj->t != HJ_OBJ) return NULL;
    for (m = obj->child; m; m = m->next) if (m->key && !strcasecmp(m->key, key)) return m;
    return NULL;
}

hj *hj_get_exact(const hj *obj, const char *key)
{
    hj *m;
    if (!obj || obj->t != HJ_OBJ) return NULL;
    for (m = obj->child; m; m = m->next) if (m->key && !strcmp(m->key, key)) return m;
    return NULL;
}

int hj_int(const hj *v, int *out)
{
    if (!v || v->t != HJ_NUM || !v->integral || v->ival < -2147483647LL - 1 || v->ival > 2147483647LL) return -1;
    *out = (int)v->ival;
    return 0;
}

size_t hj_quote(char *out, size_t len, size_t cap, const char *s, size_t n)
{
    size_t i;
#define PUT(c) do { if (len + 1 >= cap) return 0; out[len++] = (c); } while (0)
    PUT('"');
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { PUT('\\'); PUT((char)c); }
        else if (c == '\n') { PUT('\\'); PUT('n'); }
        else if (c == '\r') { PUT('\\'); PUT('r'); }
        else if (c == '\t') { PUT('\\'); PUT('t'); }
        else if (c == '\b') { PUT('\\'); PUT('b'); }
        else if (c == '\f') { PUT('\\'); PUT('f'); }
        else if (c < 0x20) {
            static const char hx[] = "0123456789abcdef";
            PUT('\\'); PUT('u'); PUT('0'); PUT('0'); PUT(hx[c >> 4]); PUT(hx[c & 15]);
        } else PUT((char)c);
    }
    PUT('"');
#undef PUT
    out[len] = 0;
    return len;
}

size_t hj_compact(const char *in, size_t n, char *out, size_t cap)
{
    size_t i, o = 0; int q = 0, esc = 0;
    for (i = 0; i < n; i++) {
        char c = in[i];
        if (!q && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) continue;
        if (o + 1 >= cap) return 0;
        out[o++] = c;
        if (q) { if (esc) esc = 0; else if (c == '\\') esc = 1; else if (c == '"') q = 0; }
        else if (c == '"') q = 1;
    }
    out[o] = 0;
    return o;
}

long hj_object_end(const char *p, size_t n)
{
    size_t i = 0; int depth = 0, q = 0, esc = 0;
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r')) i++;
    if (i == n) return 0;
    if (p[i] != '{') return -1;
    for (; i < n; i++) {
        char c = p[i];
        if (q) { if (esc) esc = 0; else if (c == '\\') esc = 1; else if (c == '"') q = 0; continue; }
        if (c == '"') q = 1;
        else if (c == '{' || c == '[') { if (++depth > 32) return -1; }
        else if (c == '}' || c == ']') { if (--depth == 0) return (long)i + 1; }
    }
    return 0;
}
