#!/usr/bin/env python3
"""Send test datagrams to the HillsonOS desktop UDP echo server."""

from __future__ import annotations

import argparse
import socket
import time


def main() -> None:
    parser = argparse.ArgumentParser(
        description="HillsonOS UDP server client", add_help=False
    )
    parser.add_argument("--help", action="help", help="show this help message and exit")
    parser.add_argument("-h", "--host", dest="host_option",
                        help="HillsonOS IPv4 address")
    parser.add_argument("host", nargs="?",
                        help="HillsonOS IPv4 address (alternative to -h)")
    parser.add_argument("text", nargs="?",
                        help="message text (alternative to --message)")
    parser.add_argument("--port", type=int, default=46000)
    parser.add_argument("--message", dest="message_option")
    parser.add_argument("--count", type=int, default=1)
    parser.add_argument("--interval", type=float, default=1.0)
    parser.add_argument("--timeout", type=float, default=3.0)
    args = parser.parse_args()

    target_host = args.host_option or args.host
    if not target_host:
        parser.error("HillsonOS address is required: use -h <IPv4> or positional host")
    message = args.message_option or args.text or "hello from Windows"

    if not 1 <= args.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    if args.count < 1:
        parser.error("--count must be at least 1")

    peer = (target_host, args.port)
    received = 0
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(args.timeout)
        for sequence in range(1, args.count + 1):
            payload = f"{message} seq={sequence}".encode("utf-8")
            started = time.perf_counter()
            sock.sendto(payload, peer)
            local = sock.getsockname()
            print(
                f"sent source={local[0]}:{local[1]} "
                f"target={peer[0]}:{peer[1]} bytes={len(payload)}"
            )
            try:
                reply, source = sock.recvfrom(2048)
            except (TimeoutError, OSError) as error:
                print(f"no echo seq={sequence}: {error}")
            else:
                elapsed_ms = (time.perf_counter() - started) * 1000.0
                ok = reply == payload
                received += int(ok)
                print(
                    f"received source={source[0]}:{source[1]} "
                    f"bytes={len(reply)} rtt_ms={elapsed_ms:.2f} "
                    f"match={ok} data={reply!r}"
                )
            if sequence != args.count:
                time.sleep(args.interval)

    print(f"complete sent={args.count} matched_echoes={received}")
    raise SystemExit(0 if received == args.count else 1)


if __name__ == "__main__":
    main()
