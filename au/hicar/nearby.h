/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * HiCar "nearby" control channel, car side, plaintext only. Pure byte logic,
 * no I/O, so it is unit-tested on the host (au/hicar/test_nearby.c).
 *
 * Wire facts (from the published receivers: GGBondLab/OpenHC core:nearby,
 * huducat586/hicar-android-receiver NearbyWire, Aki894/CarLink; no vendor
 * code or constants are used):
 *
 *   EA integer   7 bits per byte, least significant group first, the last
 *                byte has bit 7 set ("80" = 0, "1b81" = 155), at most 4 bytes.
 *   TLV          EA(tag) EA(length) value.
 *   frame        7F EA(type) EA(flag) EA(flag length) flag-value
 *                EA(payload length) payload CRC16/ARC (little endian, over
 *                7F..payload). flag bit 0 = payload encrypted; the flag
 *                value then holds TLV(1, 8-byte seed). Plaintext = "80 80".
 *   type 0       channel management: 1/2 version, 3 phone summary / 4 car
 *                deviceId text, 5/6 encryption switch, 7/8 Bluetooth address
 *                text, 15 connectId (6 decimal digits, sent by the car first).
 *   type 4 / 2   resource / message layer: TLV(3) socket request
 *                = EA(channel) EA(business) EA(n) tag EA(protocol) [EA(n) uuid],
 *                TLV(4) answer = EA(status) EA(port) + the request fields.
 *   carInfo      91-byte USB vendor request (0x40, 0x34, wValue 0, wIndex 0xA0)
 *                "hwnearby" u16le(91) 01 00 00 01 01 00 00 01 01, then 1-byte
 *                TLVs: 01 model(3) 02 sub(1) 03 deviceId(32) 04 bt(6)
 *                06 ip-text(14) 07 port(u32le).
 *   deviceId     SHA-256 of the upper-case hex text of model(3) sub(1) bt(6);
 *                bt 02:00:00:00:00:00 ("unavailable") hashes as six zero bytes.
 */
#ifndef HICAR_NEARBY_H
#define HICAR_NEARBY_H
#include <stddef.h>
#include <stdint.h>

#define NB_MAX_PAYLOAD   65536
#define NB_MAX_FLAGVAL   256
#define NB_CARINFO_LEN   91
#define NB_CARINFO_REQTYPE 0x40
#define NB_CARINFO_REQ     0x34
#define NB_CARINFO_VALUE   0
#define NB_CARINFO_INDEX   0xA0
#define NB_BUSINESS_AUTH  19
#define NB_BUSINESS_DMSDP 20

/* Output buffer over caller storage; err is set (and writes stop) on overflow. */
typedef struct { uint8_t *p; size_t len, cap; int err; } nb_buf;
void nb_buf_init(nb_buf *b, uint8_t *storage, size_t cap);
void nb_put(nb_buf *b, const void *data, size_t n);
void nb_ea(nb_buf *b, uint32_t v);
void nb_tlv(nb_buf *b, uint32_t tag, const void *v, size_t n);

/* Decode one EA at p[0..n): bytes used, 0 = need more data, -1 = malformed. */
int nb_ea_decode(const uint8_t *p, size_t n, uint32_t *val);
uint16_t nb_crc16_arc(const uint8_t *p, size_t n);

/* Plaintext frame; returns the encoded length, 0 if it does not fit. */
size_t nb_frame_encode(uint32_t type, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap);

typedef struct {
    uint32_t type, flag;
    const uint8_t *flagval; size_t flaglen;
    const uint8_t *payload; size_t plen;
} nb_frame;
/* One frame from the start of p: bytes consumed, 0 = incomplete, -1 = bad
 * marker, length or CRC (the stream cannot be resynchronised). */
int nb_frame_decode(const uint8_t *p, size_t n, nb_frame *f);

typedef struct { uint32_t tag; const uint8_t *v; size_t n; } nb_item;
/* Next TLV at *pos: 1 = item, 0 = end, -1 = malformed. */
int nb_tlv_next(const uint8_t *p, size_t n, size_t *pos, nb_item *it);

/* bt: the address carInfo and the BT request announce. id_bt (when id_bt_set): the address the deviceId
 * (and so the phone's trust record) is computed from instead (14.16: the unit's real address announced,
 * the deviceId kept from the address the phone was paired with). */
typedef struct { uint8_t model[3]; uint8_t sub; uint8_t bt[6]; uint8_t id_bt[6]; int id_bt_set; } nb_identity;
int nb_parse_model(const char *hex8, nb_identity *id);   /* "00048000" = model 000480, sub 00; clears the rest */
int nb_parse_bt(const char *text, uint8_t bt[6]);        /* "AA:BB:CC:DD:EE:FF" */
void nb_hex(const uint8_t *p, size_t n, int upper, char *out); /* out: 2n+1 chars */
void nb_device_id(const nb_identity *id, uint8_t out[32]);
void nb_bt_text(const uint8_t bt[6], char out[18]);
/* ip must be canonical dotted IPv4 of exactly 14 characters. 0 = ok. */
int nb_carinfo(const nb_identity *id, const char *ip, uint32_t port, uint8_t out[NB_CARINFO_LEN]);

/* What the phone said in one channel-management payload. -1 = not present. */
typedef struct {
    long version;      /* tag 1 */
    long enc_request;  /* tag 5, first value byte */
    int summary;       /* tag 3 present */
    int bt_request;    /* tag 7 present */
    int unknown;       /* other tags (16, 18 in the first packet) */
} nb_cm_info;
/* Answer one plaintext type-0 payload: tag 1 -> 2{02}, 3 -> 4(deviceId text),
 * 5 -> 6{decline ? 00 : echo}, 7 -> 8(bt text). The answer payload goes to
 * reply (empty if nothing needs an answer). Returns -1 if malformed. */
int nb_cm_answer(const uint8_t *payload, size_t n, const nb_identity *id, int decline,
                 nb_buf *reply, nb_cm_info *info);

typedef struct {
    uint32_t channel, business, protocol;
    const uint8_t *tag; size_t taglen;
    int has_uuid;
} nb_sock_req;
/* Parse the value of TLV(3). 0 = ok, -1 = malformed. */
int nb_sock_parse(const uint8_t *v, size_t n, nb_sock_req *r);
/* TLV(4) rejecting r: status 1, port 0, same channel/business/tag, protocol 0. */
void nb_sock_reject(const nb_sock_req *r, nb_buf *payload);
/* TLV(4) accepting r: status 0, the TCP port the car listens on, same channel/business/tag,
 * protocol 1 (TCP). The phone then connects to that port (business 19: the auth connection). */
void nb_sock_accept(const nb_sock_req *r, uint32_t port, nb_buf *payload);
#endif
