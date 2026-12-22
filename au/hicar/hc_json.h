/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Small JSON reader/writer for the HiCar auth channel: a parsed tree (strict
 * RFC 8259 syntax, depth <= 32, duplicate keys allowed and the first one wins
 * on lookup), case-insensitive key lookup as cJSON_GetObjectItem does (the
 * phone's HiChain library uses cJSON), and string quoting for the envelope.
 */
#ifndef HICAR_HC_JSON_H
#define HICAR_HC_JSON_H
#include <stddef.h>
#include <stdint.h>

typedef enum { HJ_NULL, HJ_BOOL, HJ_NUM, HJ_STR, HJ_ARR, HJ_OBJ } hj_type;
typedef struct hj {
    hj_type t;
    int b;                 /* HJ_BOOL */
    double num;            /* HJ_NUM */
    int integral;          /* HJ_NUM: written without fraction or exponent */
    long long ival;        /* HJ_NUM when integral */
    char *s; size_t slen;  /* HJ_STR, NUL-terminated UTF-8 (may contain NUL from \u0000) */
    char *key;             /* member name inside an object */
    struct hj *child, *next;
} hj;

/* Parse exactly one JSON value (surrounding whitespace allowed). NULL on any error. */
hj *hj_parse(const char *text, size_t n);
void hj_free(hj *v);
hj *hj_get(const hj *obj, const char *key);        /* case-insensitive, first match */
hj *hj_get_exact(const hj *obj, const char *key);  /* case-sensitive, first match */
/* The integer value of a number that is integral and fits an int; 0 = ok. */
int hj_int(const hj *v, int *out);

/* Append a quoted JSON string to out (escapes ", \ and control characters; other
 * bytes, including UTF-8, are copied). Returns the new length, or 0 if it does not fit. */
size_t hj_quote(char *out, size_t len, size_t cap, const char *s, size_t n);
/* Copy text dropping whitespace outside strings (JSON text in, compact JSON out). */
size_t hj_compact(const char *in, size_t n, char *out, size_t cap);

/* End of the first JSON object in p[0..n) that starts at a '{' after optional
 * whitespace: 1 + index of its closing '}', 0 = incomplete, -1 = not an object. */
long hj_object_end(const char *p, size_t n);
#endif
