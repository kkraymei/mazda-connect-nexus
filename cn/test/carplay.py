# SPDX-License-Identifier: AGPL-3.0-or-later
"""Synthetic inbound iAP2 link, including a bad checksum and a malformed TLV."""
import struct
import sys


def u16(x):
    return struct.pack(">H", x)


def field(tag, value):
    return u16(len(value) + 4) + u16(tag) + value


def message(kind, body):
    return b"@@" + u16(6 + len(body)) + u16(kind) + body


def plan(index, kind):
    return message(0x5202, field(1, u16(index)) + field(3, bytes([kind])))


def guide(index, meters):
    return message(0x5201, field(13, u16(index) + u16(index + 1)) +
                   field(10, struct.pack(">I", meters)))


def checked(data):
    return data + bytes([-sum(data) & 255])


for seq, body in enumerate([
    plan(0, 11) + plan(1, 1) + plan(2, 2),
    guide(1, 352), guide(1, 351),
    guide(2, 666),  # corrupt checksum
    message(0x5201, field(1, b"\0") + b"\0\3\0\1"),
    message(0x5201, field(13, u16(2))),  # no stale distance
    message(0x5201, field(10, struct.pack(">I", 524))),
    plan(0, 11), guide(2, 60), plan(2, 4),
    message(0x5201, field(1, b"\2")),
    guide(2, 80),  # old plan has been discarded
]):
    header = b"\xffZ" + u16(len(body) + 10) + bytes([64, seq, 0, 1])
    packet = checked(header) + checked(body)
    if seq == 3:
        packet = packet[:-1] + bytes([packet[-1] ^ 1])
    sys.stdout.buffer.write(packet)
