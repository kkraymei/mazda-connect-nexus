/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The HiCar auth connection (business 19), car side: after the car accepts the
 * phone's socket request on the control channel and names a TCP port, the
 * phone connects there and both sides exchange UTF-8 JSON objects back to back
 * (no length header, no separator):
 *
 *   phone  {"oper_type":1,"data":"{\"deviceId\":..,\"has_pin\":..,\"usb_connection\":..}",..}
 *   car    {"version":V,"discover_type":1,"oper_type":1,"data":"<car info>","usb_connection":true
 *           [,"pin_code":"NNNNNN"]}      (wired first pairing: the car hands the PIN over)
 *   both   {"version":V,"discover_type":1,"oper_type":3,"data":"<HiChain message>"}
 *
 * The HiChain messages go to hichain.c. Wire facts from GGBondLab/OpenHC
 * core:auth (HiCarAuthSession) and huducat586/hicar-android-receiver
 * (AuthBusiness); V comes from the configuration (the receiver uses "A_0").
 * Pure logic: bytes in, bytes and notes out.
 */
#ifndef HICAR_HC_AUTH_H
#define HICAR_HC_AUTH_H
#include "hichain.h"

enum { HA_RUNNING, HA_SUCCEEDED, HA_FAILED };
enum { HA_MODE_NONE, HA_MODE_PIN, HA_MODE_TRUSTED };

typedef struct {
    /* what the caller does with the output */
    void (*send)(void *ctx, const char *bytes, size_t n);   /* write to the auth connection */
    void (*note)(void *ctx, const char *text);              /* diagnostics: no ids, PIN or keys */
    void *ctx;
} ha_io;

typedef struct {
    /* configuration */
    char self_id[HC_MAX_ID + 1];
    char version[64];
    char info[512];          /* car info JSON object text (built by ha_init) */
    char pin[7];
    hc_trust *trust;
    hc_rand_fn rnd; void *rctx;
    /* state */
    char buf[10240 + 1]; size_t have;
    int handshakes, hichain_seen, status, mode;
    int have_srv; hc_server srv;
    char phone_id[HC_MAX_ID + 1];
    char phone_version[64];
    char fail[160];          /* why it failed (no secrets) */
    uint8_t key[HC_KEY_LEN];
    int trust_changed;
} ha_session;

/* self: the car's auth id (the 64-hex deviceId); version: the envelope "version";
 * model: 8 hex digits; brand: shown on the phone; pin: 6 digits, handed to the phone
 * when it asks for first pairing. 0 = ok. */
int ha_init(ha_session *a, const char *self, const char *version, const char *model, const char *brand,
            const char *pin, hc_trust *trust, hc_rand_fn rnd, void *rctx);
/* 14.15: one more string key in the car info (after ha_init, before the handshake). 0 = ok, -1 = no room. */
int ha_add_info(ha_session *a, const char *key, const char *value);
/* Feed bytes from the connection. Returns the status (HA_RUNNING / HA_SUCCEEDED / HA_FAILED). */
int ha_feed(ha_session *a, const uint8_t *p, size_t n, const ha_io *io);
void ha_free(ha_session *a);
#endif
