// SPDX-License-Identifier: AGPL-3.0-or-later
//
// iAP2 link/session decoder. The parser intentionally keeps all state in a
// fixed-size object and makes no heap allocations, so it is safe to run on the
// devicemanager receive threads and easy to exercise on a host.

#include "iap2_parser.h"

#include <string.h>

namespace {

uint16_t read_be16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void zero_packet_info(iap2_link_info *info)
{
    memset(info, 0, sizeof(*info));
}

void zero_sync_info(iap2_sync_info *info)
{
    memset(info, 0, sizeof(*info));
}

void init_event(const iap2_parser *parser, const iap2_stream_state *stream,
                iap2_direction direction, iap2_transport transport,
                iap2_event *event)
{
    memset(event, 0, sizeof(*event));
    event->direction = direction;
    event->transport = transport;
    (void)parser;
    (void)stream;
}

void emit(iap2_event_callback callback, void *user, const iap2_event *event)
{
    if (callback) callback(user, event);
}

size_t find_next_marker(const uint8_t *data, size_t size)
{
    if (!data || size < 2) return size;
    for (size_t i = 0; i + 1 < size; ++i) {
        if (data[i] == IAP2_SOP0 &&
            (data[i + 1] == IAP2_SOP1 || data[i + 1] == IAP2_IAP1_SOP1)) {
            return i;
        }
    }
    return size;
}

uint8_t checksum_ok(const uint8_t *data, size_t length, uint8_t stored)
{
    unsigned sum = stored;
    for (size_t i = 0; i < length; ++i) sum += data[i];
    return (sum & 0xFFu) == 0u ? 1u : 0u;
}

void emit_error(iap2_event_callback callback, void *user,
                const iap2_parser *parser, iap2_direction direction,
                iap2_transport transport, const char *error,
                const uint8_t *packet, size_t packet_size)
{
    iap2_event event;
    init_event(parser, nullptr, direction, transport, &event);
    event.kind = IAP2_EVENT_STREAM_ERROR;
    event.packet = packet;
    event.packet_size = packet_size;
    event.error = error;
    emit(callback, user, &event);
}

uint16_t count_parameters(const uint8_t *message, size_t message_size)
{
    if (!message || message_size < IAP2_CONTROL_HEADER_SIZE) return 0;
    uint16_t count = 0;
    size_t off = IAP2_CONTROL_HEADER_SIZE;
    while (off + 4 <= message_size) {
        uint16_t tlv_len = read_be16(message + off);
        if (tlv_len < 4 || off + tlv_len > message_size) break;
        ++count;
        off += tlv_len;
    }
    return count;
}

void update_session_map(iap2_parser *parser, const iap2_sync_info *sync)
{
    for (size_t i = 0; i < sync->session_count; ++i) {
        parser->session_type[sync->session_ids[i]] = sync->session_types[i];
        parser->session_seen[sync->session_ids[i]] = 1;
    }
}

void parse_sync_payload(iap2_parser *parser, iap2_direction direction,
                        iap2_transport transport, const uint8_t *packet,
                        size_t packet_size, const uint8_t *payload,
                        size_t payload_size, iap2_event_callback callback,
                        void *user)
{
    iap2_event event;
    init_event(parser, nullptr, direction, transport, &event);
    zero_sync_info(&event.sync);

    event.kind = IAP2_EVENT_LINK_SYNC;
    event.packet = packet;
    event.packet_size = packet_size;

    if (payload_size >= 10) {
        event.sync.link_version = payload[0];
        event.sync.max_outstanding_packets = payload[1];
        event.sync.max_received_packet_length = read_be16(payload + 2);
        event.sync.retransmission_timeout_ms = read_be16(payload + 4);
        event.sync.cumulative_ack_timeout_ms = read_be16(payload + 6);
        event.sync.max_retransmissions = payload[8];
        event.sync.max_cumulative_acks = payload[9];

        size_t off = 10;
        while (off + 3 <= payload_size &&
               event.sync.session_count < IAP2_MAX_SYNC_SESSIONS) {
            size_t n = event.sync.session_count++;
            event.sync.session_ids[n] = payload[off];
            event.sync.session_types[n] = payload[off + 1];
            event.sync.session_versions[n] = payload[off + 2];
            off += 3;
        }
        parser->link_established = 1;
        update_session_map(parser, &event.sync);
    } else {
        event.error = "SYN payload shorter than 10 bytes";
    }

    emit(callback, user, &event);
}

void process_link_packet(iap2_parser *parser, iap2_direction direction,
                         iap2_transport transport, const uint8_t *packet,
                         size_t packet_size, size_t original_available,
                         iap2_event_callback callback, void *user)
{
    iap2_event event;
    init_event(parser, nullptr, direction, transport, &event);
    zero_packet_info(&event.link);

    const uint16_t declared_length = read_be16(packet + 2);
    const uint8_t control = packet[4];
    const uint8_t sequence = packet[5];
    const uint8_t acknowledgement = packet[6];
    const uint8_t session_id = packet[7];
    const uint8_t header_checksum = packet[8];
    const size_t wire_payload_length =
        declared_length >= IAP2_LINK_HEADER_SIZE
            ? static_cast<size_t>(declared_length - IAP2_LINK_HEADER_SIZE)
            : 0;
    const uint8_t payload_checksum_present = wire_payload_length > 0;
    const size_t payload_data_length =
        payload_checksum_present ? wire_payload_length - 1 : 0;
    const uint8_t payload_checksum =
        payload_checksum_present ? packet[declared_length - 1] : 0;
    const uint8_t header_ok =
        checksum_ok(packet, 8, header_checksum);
    const uint8_t payload_ok =
        payload_checksum_present
            ? checksum_ok(packet + IAP2_LINK_HEADER_SIZE,
                          wire_payload_length - 1, payload_checksum)
            : 1u;

    event.kind = IAP2_EVENT_LINK_PACKET;
    event.packet = packet;
    event.packet_size = packet_size;
    event.link.packet_length = declared_length;
    event.link.payload_length = static_cast<uint32_t>(payload_data_length);
    event.link.control = control;
    event.link.sequence = sequence;
    event.link.acknowledgement = acknowledgement;
    event.link.session_id = session_id;
    event.link.header_checksum = header_checksum;
    event.link.payload_checksum = payload_checksum;
    event.link.header_checksum_ok = header_ok;
    event.link.payload_checksum_present = payload_checksum_present;
    event.link.payload_checksum_ok = payload_ok;
    emit(callback, user, &event);

    if (!header_ok || !payload_ok) {
        emit_error(callback, user, parser, direction, transport,
                   !header_ok ? "iAP2 header checksum mismatch"
                              : "iAP2 payload checksum mismatch",
                   packet, packet_size);
    }

    if ((control & IAP2_CTRL_RST) != 0) {
        parser->link_established = 0;
        memset(parser->session_seen, 0, sizeof(parser->session_seen));
    }

    if ((control & IAP2_CTRL_SYN) != 0) {
        parse_sync_payload(parser, direction, transport, packet, packet_size,
                           packet + IAP2_LINK_HEADER_SIZE, payload_data_length,
                           callback, user);
        return;
    }

    if (payload_data_length == 0) return;

    const uint8_t *payload = packet + IAP2_LINK_HEADER_SIZE;
    const uint8_t session_type =
        parser->session_seen[session_id] ? parser->session_type[session_id] : 0;
    const uint8_t session_type_known = parser->session_seen[session_id];
    size_t off = 0;
    uint16_t message_count = 0;

    // Control-session messages are self-describing (40 40 + length + id).
    // Detecting the SOM instead of relying only on the SYN session map also
    // catches the first control exchange on firmware that sends it before the
    // map has been observed in this direction.
    while (off + IAP2_CONTROL_HEADER_SIZE <= payload_data_length &&
           payload[off] == IAP2_CONTROL_SOM0 &&
           payload[off + 1] == IAP2_CONTROL_SOM1) {
        const uint16_t message_length = read_be16(payload + off + 2);
        if (message_length < IAP2_CONTROL_HEADER_SIZE ||
            off + message_length > payload_data_length) {
            break;
        }

        iap2_event control_event;
        init_event(parser, nullptr, direction, transport, &control_event);
        control_event.kind = IAP2_EVENT_CONTROL_MESSAGE;
        control_event.packet = packet;
        control_event.packet_size = packet_size;
        control_event.link = event.link;
        control_event.message = payload + off;
        control_event.message_size = message_length;
        control_event.message_id = read_be16(payload + off + 4);
        control_event.message_length = message_length;
        control_event.parameter_count =
            count_parameters(payload + off, message_length);
        control_event.session_type = session_type;
        control_event.session_type_known = session_type_known;
        emit(callback, user, &control_event);

        off += message_length;
        ++message_count;
    }

    if (message_count == 0) {
        iap2_event session_event;
        init_event(parser, nullptr, direction, transport, &session_event);
        session_event.kind = IAP2_EVENT_SESSION_PAYLOAD;
        session_event.packet = packet;
        session_event.packet_size = packet_size;
        session_event.link = event.link;
        session_event.message = payload;
        session_event.message_size = payload_data_length;
        session_event.session_type = session_type;
        session_event.session_type_known = session_type_known;
        emit(callback, user, &session_event);
    }

    if (declared_length > original_available) {
        emit_error(callback, user, parser, direction, transport,
                   "internal iAP2 reassembly length error",
                   packet, packet_size);
    }
}

void feed_stream(iap2_parser *parser, iap2_stream_state *stream,
                 iap2_direction direction, iap2_transport transport,
                 const uint8_t *data, size_t length,
                 iap2_event_callback callback, void *user)
{
    if (!stream || !data || length == 0) return;
    stream->total_bytes += length;

    if (length > sizeof(stream->data) - stream->used) {
        stream->dropped_bytes += stream->used + length;
        stream->used = 0;
        emit_error(callback, user, parser, direction, transport,
                   "iAP2 reassembly buffer overflow", data,
                   length < sizeof(stream->data) ? length : sizeof(stream->data));
        return;
    }

    memcpy(stream->data + stream->used, data, length);
    stream->used += length;

    size_t consumed = 0;
    while (consumed < stream->used) {
        const size_t available = stream->used - consumed;
        const uint8_t *base = stream->data + consumed;

        if (available < 2) break;

        if (base[0] == IAP2_SOP0 && base[1] == IAP2_IAP1_SOP1) {
            iap2_event event;
            init_event(parser, stream, direction, transport, &event);
            event.kind = IAP2_EVENT_RAW_PROBE;
            event.packet = base;
            event.packet_size = available < 6 ? available : 6;
            event.error = "iAP1 detection probe";
            parser->saw_iap1_probe = 1;
            emit(callback, user, &event);
            consumed += event.packet_size;
            continue;
        }

        if (base[0] != IAP2_SOP0 || base[1] != IAP2_SOP1) {
            const size_t marker = find_next_marker(base, available);
            stream->dropped_bytes += marker;
            consumed += marker;
            if (marker == available) break;
            continue;
        }

        if (available < 4) break;
        const uint16_t declared_length = read_be16(base + 2);
        if (declared_length < IAP2_LINK_HEADER_SIZE) {
            stream->dropped_bytes += 1;
            consumed += 1;
            continue;
        }
        if (available < declared_length) break;

        process_link_packet(parser, direction, transport, base,
                            declared_length, available, callback, user);
        consumed += declared_length;
    }

    if (consumed > 0) {
        if (consumed < stream->used) {
            memmove(stream->data, stream->data + consumed,
                    stream->used - consumed);
        }
        stream->used -= consumed;
    }

    // If random binary noise contains no possible SOP prefix, do not retain
    // an ever-growing buffer. Preserve only a trailing 0xFF, the first byte of
    // a marker split across two transfers.
    if (stream->used > 0 && find_next_marker(stream->data, stream->used) ==
                                stream->used) {
        if (stream->data[stream->used - 1] == IAP2_SOP0) {
            stream->dropped_bytes += stream->used - 1;
            stream->data[0] = IAP2_SOP0;
            stream->used = 1;
        } else {
            stream->dropped_bytes += stream->used;
            stream->used = 0;
        }
    }
}

}  // namespace

extern "C" void iap2_parser_init(iap2_parser *parser)
{
    if (!parser) return;
    memset(parser, 0, sizeof(*parser));
}

extern "C" void iap2_parser_reset(iap2_parser *parser)
{
    iap2_parser_init(parser);
}

extern "C" void iap2_parser_feed(iap2_parser *parser, iap2_direction direction,
                                 iap2_transport transport, const void *data,
                                 size_t length, iap2_event_callback callback,
                                 void *user)
{
    if (!parser || direction > IAP2_DIRECTION_INBOUND) return;
    feed_stream(parser, &parser->streams[static_cast<int>(direction)],
                direction, transport, static_cast<const uint8_t *>(data),
                length, callback, user);
}

extern "C" int iap2_tlv_next(const uint8_t *message, size_t message_length,
                             size_t *cursor, iap2_tlv *tlv)
{
    if (!message || !cursor || !tlv) return -1;
    if (*cursor < IAP2_CONTROL_HEADER_SIZE) {
        *cursor = IAP2_CONTROL_HEADER_SIZE;
    }
    if (*cursor == message_length) return 0;
    if (*cursor + 4 > message_length) return -1;

    const uint16_t length = read_be16(message + *cursor);
    if (length < 4 || *cursor + length > message_length) return -1;

    tlv->length = length;
    tlv->id = read_be16(message + *cursor + 2);
    tlv->data = message + *cursor + 4;
    tlv->data_length = static_cast<size_t>(length - 4);
    *cursor += length;
    return 1;
}

extern "C" const char *iap2_control_message_name(uint16_t id)
{
    switch (id) {
        case 0xAA00: return "RequestAuthenticationCertificate";
        case 0xAA01: return "AuthenticationCertificate";
        case 0xAA02: return "RequestAuthenticationChallengeResponse";
        case 0xAA03: return "AuthenticationResponse";
        case 0xAA04: return "AuthenticationFailed";
        case 0xAA05: return "AuthenticationSucceeded";
        case 0xAA06: return "AccessoryAuthenticationSerialNumber";
        case 0xAA10: return "RequestDeviceAuthenticationCertificate";
        case 0xAA11: return "DeviceAuthenticationCertificate";
        case 0xAA12: return "RequestDeviceAuthenticationChallengeResponse";
        case 0xAA13: return "DeviceAuthenticationResponse";
        case 0xAA14: return "DeviceAuthenticationFailed";
        case 0xAA15: return "DeviceAuthenticationSucceeded";
        case 0x1D00: return "StartIdentification";
        case 0x1D01: return "IdentificationInformation";
        case 0x1D02: return "IdentificationAccepted";
        case 0x1D03: return "IdentificationRejected";
        case 0x1D05: return "CancelIdentification";
        case 0x1D06: return "IdentificationInformationUpdate";
        case 0x4154: return "StartCallStateUpdates";
        case 0x4155: return "CallStateUpdate";
        case 0x4156: return "StopCallStateUpdates";
        case 0x4157: return "StartCommunicationsUpdates";
        case 0x4158: return "CommunicationsUpdate";
        case 0x4159: return "StopCommunicationsUpdates";
        case 0x4E0D: return "WirelessCarPlayUpdate";
        case 0x4E0E: return "DeviceTransportIdentifierNotification";
        case 0x5200: return "StartRouteGuidanceUpdates";
        case 0x5201: return "RouteGuidanceUpdate";
        case 0x5202: return "RouteGuidanceManeuverUpdate";
        case 0x5203: return "StopRouteGuidanceUpdates";
        case 0x6800: return "StartHID";
        case 0x6801: return "DeviceHIDReport";
        case 0x6802: return "AccessoryHIDReport";
        case 0x6803: return "StopHID";
        case 0xEA00: return "StartExternalAccessoryProtocolSession";
        case 0xEA01: return "StopExternalAccessoryProtocolSession";
        case 0xEA02: return "RequestAppLaunch";
        case 0xEA03: return "StatusExternalAccessoryProtocolSession";
        default:     return "Unknown";
    }
}

extern "C" const char *iap2_control_message_source(uint16_t id)
{
    switch (id) {
        case 0xAA01: case 0xAA03: case 0xAA06:
        case 0xAA10: case 0xAA12: case 0xAA14: case 0xAA15:
        case 0x1D01: case 0x1D05: case 0x1D06:
            return "Accessory";
        case 0xAA00: case 0xAA02: case 0xAA04: case 0xAA05:
        case 0xAA11: case 0xAA13:
        case 0x1D00: case 0x1D02: case 0x1D03:
            return "Device";
        default:
            return "?";
    }
}

extern "C" const char *iap2_session_type_name(uint8_t session_type)
{
    switch (session_type) {
        case 0: return "Control";
        case 1: return "FileTransfer";
        case 2: return "ExternalAccessory";
        default: return "Unknown";
    }
}

extern "C" const char *iap2_control_flag_name(uint8_t control)
{
    if ((control & IAP2_CTRL_RST) != 0) return "RST";
    if ((control & IAP2_CTRL_SLP) != 0) return "SLP";
    if ((control & IAP2_CTRL_SYN) != 0 && (control & IAP2_CTRL_ACK) != 0)
        return "SYN+ACK";
    if ((control & IAP2_CTRL_SYN) != 0) return "SYN";
    if ((control & IAP2_CTRL_EAK) != 0) return "EAK";
    if ((control & IAP2_CTRL_ACK) != 0) return "ACK/DATA";
    return "LINK";
}
