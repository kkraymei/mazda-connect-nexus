# SPDX-License-Identifier: AGPL-3.0-or-later
"""Bridge the app's local CarLife TCP channels to the ARM probe's test streams."""
import argparse
from contextlib import ExitStack
from dataclasses import dataclass
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import threading


PORTS = (7240, 8240, 9240, 9241, 9242, 9340, 9440)
CHANNEL_NAMES = ("command", "video", "media", "navigation", "voice", "controls", "car-data")
MAX_PACKET = 4 * 1024 * 1024


@dataclass
class Traffic:
    sent_frames: int = 0
    sent_bytes: int = 0
    received_frames: int = 0
    received_bytes: int = 0
    closed: bool = False


def mumu_serial(adb, instance):
    cli = Path(adb).with_name("mumu-cli.exe")
    info = json.loads(subprocess.check_output(
        [str(cli), "info", "-v", str(instance)], encoding="utf-8", timeout=15
    ))
    if str(info.get("index")) != str(instance) or not info.get("is_android_started"):
        raise ValueError(f"MuMu instance {instance} must be booted")
    host, port = info.get("adb_host_ip"), int(info.get("adb_port", 0))
    if host != "127.0.0.1" or not 1 <= port <= 65535:
        raise ValueError(f"MuMu instance {instance} has no local ADB endpoint")
    serial = f"{host}:{port}"
    subprocess.run([adb, "connect", serial], check=True, timeout=10)
    return serial


def exact(read, size, eof=False):
    data = bytearray()
    while len(data) < size:
        chunk = read(size - len(data))
        if not chunk:
            if eof and not data:
                return None
            raise EOFError("truncated CarLife packet")
        data.extend(chunk)
    return data


def forward_channels(adb, resources, ports):
    streams = {}
    for channel, remote_port in enumerate(ports, 1):
        local_port = subprocess.check_output(
            [*adb, "forward", "tcp:0", f"tcp:{remote_port}"], text=True, timeout=5
        ).strip()
        resources.callback(subprocess.run, [*adb, "forward", "--remove", f"tcp:{local_port}"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5)
        streams[channel] = resources.enter_context(
            socket.create_connection(("127.0.0.1", int(local_port)), timeout=3)
        )
        streams[channel].settimeout(None)
    return streams


def incoming(channel, peer, probe_input, lock, traffic):
    header_size = 8 if channel in (1, 6) else 12
    length_field = ">H" if header_size == 8 else ">I"

    def read(size):
        chunk = peer.recv(size)
        traffic.received_bytes += len(chunk)
        if not chunk:
            traffic.closed = True
        return chunk

    while True:
        header = exact(read, header_size, eof=True)
        if header is None:
            return
        length, = struct.unpack_from(length_field, header)
        if length > MAX_PACKET - header_size:
            raise ValueError(f"oversized CarLife frame on channel {channel}")
        body = exact(read, length)
        traffic.received_frames += 1
        with lock:
            probe_input.write(struct.pack(">II", channel, header_size + length) + header + body)
            probe_input.flush()


def outgoing(probe_output, streams, traffic):
    while True:
        header = exact(probe_output.read, 8, eof=True)
        if header is None:
            return
        channel, length = struct.unpack(">II", header)
        if channel not in streams or not 8 <= length <= MAX_PACKET:
            raise ValueError(f"invalid CarLife probe frame: channel {channel}, {length} bytes")
        streams[channel].sendall(exact(probe_output.read, length))
        traffic[channel].sent_frames += 1
        traffic[channel].sent_bytes += length


def bridge(adb, command, timeout, ports=PORTS):
    with ExitStack() as resources:
        streams = forward_channels(adb, resources, ports)
        probe = resources.enter_context(
            subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        )
        lock = threading.Lock()
        errors = []
        ending = threading.Event()
        traffic = {channel: Traffic() for channel in streams}

        def worker(label, function, *params):
            try:
                function(*params)
            except (OSError, EOFError, ValueError) as error:
                if not ending.is_set() and probe.poll() is None:
                    errors.append(f"{label}: {error}")

        threads = [
            threading.Thread(target=worker, args=(CHANNEL_NAMES[channel - 1], incoming,
                                                 channel, sock, probe.stdin, lock, traffic[channel]),
                             daemon=True)
            for channel, sock in streams.items()
        ]
        threads.append(threading.Thread(target=worker, args=("send", outgoing, probe.stdout, streams, traffic),
                                        daemon=True))
        for thread in threads:
            thread.start()
        try:
            result = probe.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            probe.kill()
            probe.wait()
            result = 124
        except BaseException:
            probe.kill()
            probe.wait()
            raise
        finally:
            ending.set()
            for channel, counts in traffic.items():
                print(f"TCP {CHANNEL_NAMES[channel - 1]} ({ports[channel - 1]}): "
                      f"TX {counts.sent_frames} frames/{counts.sent_bytes} B, "
                      f"RX {counts.received_frames} frames/{counts.received_bytes} B"
                      + (", peer closed" if counts.closed else ""), file=sys.stderr, flush=True)
            for stream in streams.values():
                try:
                    stream.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
            for thread in threads:
                thread.join(timeout=1)
        for error in errors:
            print(f"CarLife TCP bridge: {error}", flush=True)
        return result or (2 if errors else 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", required=True)
    target = parser.add_mutually_exclusive_group()
    target.add_argument("--instance", type=int, default=5, help="MuMu instance index (default: 5)")
    target.add_argument("--serial", help="explicit ADB serial for an already connected device")
    parser.add_argument("--timeout", type=int, default=55)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command or args.timeout <= 0:
        parser.error("supply a positive timeout and the ARM probe command with --stdio after --")
    try:
        serial = args.serial or mumu_serial(args.adb, args.instance)
        adb = [args.adb, "-s", serial]
        if subprocess.check_output([*adb, "get-state"], text=True, timeout=5).strip() != "device":
            raise ValueError(f"ADB device {serial} is not ready")
        return bridge(adb, command, args.timeout)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(2, f"CarLife TCP bridge: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
