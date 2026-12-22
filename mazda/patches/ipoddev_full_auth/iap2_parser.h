// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Passively decode the iAP2 link and control-session framing used by
// ipoddev_full_auth. This header has no libc/transport dependencies so the
// same implementation can be compiled into the CMU preload shim and into a
// host-side simulator/test.

#ifndef LIBPATCH_IPODDEV_FULL_AUTH_IAP2_PARSER_H
#define LIBPATCH_IPODDEV_FULL_AUTH_IAP2_PARSER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IAP2_SOP0                 0xFFu
#define IAP2_SOP1                 0x5Au
#define IAP2_IAP1_SOP1            0x55u
#define IAP2_LINK_HEADER_SIZE     9u
#define IAP2_CONTROL_SOM0         0x40u
#define IAP2_CONTROL_SOM1         0x40u
#define IAP2_CONTROL_HEADER_SIZE  6u

#define IAP2_CTRL_SYN             0x80u
#define IAP2_CTRL_ACK             0x40u
#define IAP2_CTRL_EAK             0x20u
#define IAP2_CTRL_RST             0x10u
#define IAP2_CTRL_SLP             0x08u

#define IAP2_MAX_LINK_PACKET      65535u
#define IAP2_MAX_SYNC_SESSIONS    32u

typedef enum {
    IAP2_DIRECTION_OUTBOUND = 0,
    IAP2_DIRECTION_INBOUND  = 1
} iap2_direction;

typedef enum {
    IAP2_TRANSPORT_LIBC_READ_WRITE = 0,
    IAP2_TRANSPORT_USB_BULK        = 1,
    IAP2_TRANSPORT_USB_INTERRUPT   = 2
} iap2_transport;

typedef enum {
    IAP2_EVENT_LINK_PACKET = 1,
    IAP2_EVENT_LINK_SYNC,
    IAP2_EVENT_CONTROL_MESSAGE,
    IAP2_EVENT_SESSION_PAYLOAD,
    IAP2_EVENT_RAW_PROBE,
    IAP2_EVENT_STREAM_ERROR
} iap2_event_kind;

typedef struct {
    uint16_t packet_length;
    uint32_t payload_length;
    uint8_t  control;
    uint8_t  sequence;
    uint8_t  acknowledgement;
    uint8_t  session_id;
    uint8_t  header_checksum;
    uint8_t  payload_checksum;
    uint8_t  header_checksum_ok;
    uint8_t  payload_checksum_present;
    uint8_t  payload_checksum_ok;
} iap2_link_info;

typedef struct {
    uint8_t  link_version;
    uint8_t  max_outstanding_packets;
    uint16_t max_received_packet_length;
    uint16_t retransmission_timeout_ms;
    uint16_t cumulative_ack_timeout_ms;
    uint8_t  max_retransmissions;
    uint8_t  max_cumulative_acks;
    size_t   session_count;
    uint8_t  session_ids[IAP2_MAX_SYNC_SESSIONS];
    uint8_t  session_types[IAP2_MAX_SYNC_SESSIONS];
    uint8_t  session_versions[IAP2_MAX_SYNC_SESSIONS];
} iap2_sync_info;

typedef struct {
    iap2_event_kind kind;
    iap2_direction direction;
    iap2_transport transport;

    // `packet` is the complete iAP2 link packet for LINK_PACKET, LINK_SYNC,
    // CONTROL_MESSAGE and SESSION_PAYLOAD events. For CONTROL_MESSAGE,
    // `message` points at the 0x40 0x40 control-session message inside it.
    const uint8_t *packet;
    size_t packet_size;
    const uint8_t *message;
    size_t message_size;

    iap2_link_info link;
    iap2_sync_info sync;

    uint16_t message_id;
    uint16_t message_length;
    uint16_t parameter_count;
    uint8_t  session_type;
    uint8_t  session_type_known;

    // Static string; never owned by the callback.
    const char *error;
} iap2_event;

typedef void (*iap2_event_callback)(void *user, const iap2_event *event);

typedef struct {
    uint8_t data[IAP2_MAX_LINK_PACKET];
    size_t used;
    uint64_t total_bytes;
    uint64_t dropped_bytes;
} iap2_stream_state;

typedef struct {
    iap2_stream_state streams[2];
    uint8_t session_type[256];
    uint8_t session_seen[256];
    uint8_t link_established;
    uint8_t saw_iap1_probe;
    uint8_t reserved[5];
} iap2_parser;

typedef struct {
    uint16_t id;
    uint16_t length;
    const uint8_t *data;
    size_t data_length;
} iap2_tlv;

void iap2_parser_init(iap2_parser *parser);
void iap2_parser_reset(iap2_parser *parser);
void iap2_parser_feed(iap2_parser *parser, iap2_direction direction,
                      iap2_transport transport, const void *data, size_t length,
                      iap2_event_callback callback, void *user);

// Walk the TLVs in a complete control-session message. `cursor` must start at
// zero. Returns 1 for a TLV, 0 at a clean end, and -1 on malformed/truncated
// input. Compatibility with the Apple spec: TLV length includes its 4-byte
// length/id header.
int iap2_tlv_next(const uint8_t *message, size_t message_length,
                  size_t *cursor, iap2_tlv *tlv);

const char *iap2_control_message_name(uint16_t message_id);
const char *iap2_control_message_source(uint16_t message_id);
const char *iap2_session_type_name(uint8_t session_type);
const char *iap2_control_flag_name(uint8_t control);

#ifdef __cplusplus
}
#endif

#endif  // LIBPATCH_IPODDEV_FULL_AUTH_IAP2_PARSER_H
