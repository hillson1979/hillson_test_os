#!/usr/bin/env python3
"""Windows UDP bridge from HillsonOS to the DeepSeek OpenAI-compatible API."""
import argparse
import json
import os
import socket
import time
import urllib.request
from urllib.error import HTTPError, URLError

MAGIC = b"HAI1"
REPLY_CACHE_SECONDS = 120.0
REPLY_CACHE_MAX = 32
UDP_RECEIVE_SIZE = 65535
# Keep HAI1 replies well below the Ethernet MTU.  Some Windows routes reject
# a 1400-byte UDP payload with WSAEMSGSIZE (WinError 10040) instead of
# fragmenting it.  The HillsonOS socket queue accepts this size comfortably.
REPLY_PAYLOAD_MAX = 1024

# DeepSeek does not run HillsonOS syscalls itself.  It requests one of these
# names, and the OS validates and executes the registered read-only agent.
# Keeping the allow-list on both sides prevents model text from becoming an
# arbitrary shell command.
AGENT_SYSTEM_PROMPT = """You are the remote reasoning model for HillsonOS.
Reply in Simplified Chinese by default. If the user explicitly requests a
language, always use that requested language in the final answer. Tool or
Agent result text may be written in English; that metadata must never change
the response language chosen from the user's request.

HillsonOS can execute only these registered read-only local agents:
- system_status: read current memory totals, free pages and used pages
- memory_check: run a read-only memory health check

When the user needs current/local HillsonOS information, do not claim that you
cannot execute commands. Request exactly one suitable agent by replying with
exactly [[CALL:system_status]] or [[CALL:memory_check]], with no other text.
Never invent a different tool name and never output shell commands as a tool
call. When the user message starts with "Agent result:", it also contains the
original user request. Use both sections to answer that original request and
do not request the same agent again. Follow the language requirement from the
original user request, not the language used in the Agent result metadata.
For questions that do not require local state, answer normally.
"""

def ask(url, model, api_key, prompt, timeout):
    body = json.dumps({"model": model, "messages": [
        {"role": "system", "content": AGENT_SYSTEM_PROMPT},
        {"role": "user", "content": prompt}], "stream": False}).encode()
    req = urllib.request.Request(url, body, {
        "Content-Type": "application/json",
        "Authorization": "Bearer " + api_key,
    })
    try:
        with urllib.request.urlopen(req, timeout=timeout) as response:
            data = json.loads(response.read().decode("utf-8"))
    except HTTPError as exc:
        detail = exc.read().decode("utf-8", "replace")
        raise RuntimeError(f"HTTP {exc.code}: {detail}") from exc
    except URLError as exc:
        raise RuntimeError(f"network error: {exc}") from exc
    return str(data["choices"][0]["message"]["content"])


def encode_reply(answer, limit=REPLY_PAYLOAD_MAX):
    """Encode a reply without cutting a multi-byte UTF-8 character."""
    payload = answer.encode("utf-8")
    if len(payload) <= limit:
        return payload, False
    payload = payload[:limit]
    while payload:
        try:
            payload.decode("utf-8")
            break
        except UnicodeDecodeError as exc:
            payload = payload[:exc.start]
    return payload, True

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--listen", default="0.0.0.0")
    p.add_argument("--port", type=int, default=7778)
    p.add_argument("--api-url", default="https://api.deepseek.com/chat/completions")
    p.add_argument("--model", default="deepseek-chat")
    p.add_argument("--timeout", type=float, default=45.0)
    args = p.parse_args()
    key = os.environ.get("DEEPSEEK_API_KEY")
    if not key:
        raise SystemExit("Set DEEPSEEK_API_KEY before starting the bridge")
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((args.listen, args.port))
    reply_cache = {}
    print(f"DeepSeek bridge listening on {args.listen}:{args.port}", flush=True)
    while True:
        try:
            # recvfrom(512) raises WSAEMSGSIZE on Windows for a larger UDP
            # datagram and discards it.  Receive the complete datagram first,
            # then enforce HAI1's request size below.
            packet, peer = udp.recvfrom(UDP_RECEIVE_SIZE)
            request_id = (int.from_bytes(packet[4:8], "big")
                          if len(packet) >= 8 else -1)
            print(
                f"UDP received from {peer[0]}:{peer[1]} "
                f"bytes={len(packet)} request_id={request_id}",
                flush=True,
            )
            if len(packet) < 9 or packet[:4] != MAGIC:
                print(
                    f"UDP ignored from {peer[0]}:{peer[1]}: "
                    "invalid HAI1 packet",
                    flush=True,
                )
                continue
            if len(packet) > 512:
                print(
                    f"UDP ignored from {peer[0]}:{peer[1]}: "
                    f"HAI1 request too large ({len(packet)} > 512)",
                    flush=True,
                )
                continue
            cache_key = (peer[0], peer[1], request_id, packet[8:])
            cached = reply_cache.get(cache_key)
            now = time.monotonic()
            if cached and now - cached[0] <= REPLY_CACHE_SECONDS:
                sent = udp.sendto(cached[1], peer)
                print(
                    f"UDP duplicate request_id={request_id}; "
                    f"cached reply sent={sent} target={peer[0]}:{peer[1]}",
                    flush=True,
                )
                continue
            prompt = packet[8:].decode("utf-8")
            try:
                answer = ask(args.api_url, args.model, key, prompt,
                             args.timeout)
            except Exception as exc:
                answer = "[deepseek bridge] request failed: " + str(exc)
            payload, truncated = encode_reply(answer)
            reply_packet = packet[:8] + payload
            sent = udp.sendto(reply_packet, peer)
            reply_cache[cache_key] = (now, reply_packet)
            if len(reply_cache) > REPLY_CACHE_MAX:
                oldest = min(reply_cache, key=lambda item: reply_cache[item][0])
                del reply_cache[oldest]
            print(
                f"{peer[0]}:{peer[1]} request_id={request_id} "
                f"prompt={len(packet)-8} reply={len(payload)} sent={sent} "
                f"truncated={'yes' if truncated else 'no'} "
                f"target={peer[0]}:{peer[1]}",
                flush=True,
            )
            # Print the exact UTF-8 text returned by DeepSeek.  This is
            # intentionally after sendto(): the bridge log now proves both
            # that the API produced content and that the response datagram
            # was handed to Windows' UDP stack.
            try:
                print(f"DeepSeek reply content: {answer}", flush=True)
            except UnicodeEncodeError:
                escaped = answer.encode(
                    "utf-8", "backslashreplace").decode("ascii")
                print(f"DeepSeek reply content: {escaped}", flush=True)
        except Exception as exc:
            # A malformed datagram, console encoding problem or sendto error
            # must not terminate the long-running bridge receive loop.
            print(f"Bridge packet error: {exc}", flush=True)

if __name__ == "__main__":
    main()
