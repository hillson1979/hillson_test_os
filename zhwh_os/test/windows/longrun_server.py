#!/usr/bin/env python3
"""UDP peer for HillsonOS test/longrun/longrun.elf.

The server is intentionally dependency-free and only echoes validated packets.
It can run for days and writes periodic counters to a text log.
"""

from __future__ import annotations

import argparse
import struct
import time
from pathlib import Path
from socket import AF_INET, SOCK_DGRAM, socket, timeout


MAGIC = 0x4C52524B
PAYLOAD_BYTES = 1024
PACKET = struct.Struct("<5I")
PACKET_BYTES = PACKET.size + PAYLOAD_BYTES


def checksum32(data: bytes) -> int:
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def main() -> None:
    parser = argparse.ArgumentParser(description="HillsonOS long-run UDP peer")
    parser.add_argument("--listen", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=46000)
    parser.add_argument("--log", default="longrun_server.log")
    parser.add_argument("--max-packets", type=int, default=0)
    parser.add_argument("--report-seconds", type=float, default=60.0)
    args = parser.parse_args()

    log_path = Path(args.log)
    sock = socket(AF_INET, SOCK_DGRAM)
    sock.bind((args.listen, args.port))
    sock.settimeout(1.0)
    started = time.monotonic()
    packets = bytes_seen = bad = gaps = 0
    last_sequence: dict[tuple[str, int], int] = {}
    next_report = started + args.report_seconds

    def report(now: float, prefix: str = "") -> None:
        line = (
            f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} {prefix}"
            f"uptime_s={int(now - started)} packets={packets} "
            f"bytes={bytes_seen} bad={bad} gaps={gaps}\n"
        )
        print(line, end="", flush=True)
        with log_path.open("a", encoding="utf-8") as stream:
            stream.write(line)

    print(f"listening on {args.listen}:{args.port}, log={log_path}", flush=True)
    report(started, "start ")
    try:
        while not args.max_packets or packets < args.max_packets:
            now = time.monotonic()
            if now >= next_report:
                report(now)
                next_report = now + args.report_seconds
            try:
                data, peer = sock.recvfrom(PACKET_BYTES + 64)
            except timeout:
                continue
            if len(data) != PACKET_BYTES:
                bad += 1
                report(time.monotonic(), f"bad_length peer={peer} ")
                continue
            magic, sequence, sent_seconds, payload_len, checksum = PACKET.unpack_from(data)
            payload = data[PACKET.size:]
            if (magic != MAGIC or payload_len != PAYLOAD_BYTES or
                    checksum32(payload) != checksum):
                bad += 1
                report(time.monotonic(), f"bad_packet peer={peer} ")
                continue
            previous = last_sequence.get(peer)
            if previous is not None and sequence != previous + 1:
                gaps += abs(sequence - previous - 1)
            last_sequence[peer] = sequence
            packets += 1
            bytes_seen += len(data)
            packet_line = (
                f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} received "
                f"source={peer[0]}:{peer[1]} sequence={sequence} "
                f"bytes={len(data)} sent_uptime_s={sent_seconds}\n"
            )
            print(packet_line, end="", flush=True)
            with log_path.open("a", encoding="utf-8") as stream:
                stream.write(packet_line)
            sock.sendto(data, peer)
    except KeyboardInterrupt:
        report(time.monotonic(), "stopped ")
    finally:
        sock.close()
    report(time.monotonic(), "complete ")


if __name__ == "__main__":
    main()
