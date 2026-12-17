#!/usr/bin/env python3
"""Receive periodic Hillson Agent/eBPF telemetry on the Windows model host."""

import argparse
import datetime as dt
import socket
from pathlib import Path


def main() -> None:
    parser = argparse.ArgumentParser(description="Hillson remote eBPF log sink")
    parser.add_argument("--listen", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=7778)
    parser.add_argument("--log", default="remote_ai.log")
    args = parser.parse_args()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((args.listen, args.port))
    path = Path(args.log)
    print(f"Remote log sink listening on {args.listen}:{args.port} -> {path}", flush=True)
    while True:
        data, peer = sock.recvfrom(4096)
        text = data.decode("utf-8", errors="replace").rstrip("\r\n")
        stamp = dt.datetime.now().astimezone().isoformat(timespec="seconds")
        line = f"{stamp} peer={peer[0]}:{peer[1]} {text}\n"
        with path.open("a", encoding="utf-8") as output:
            output.write(line)
        print(line, end="", flush=True)


if __name__ == "__main__":
    main()
