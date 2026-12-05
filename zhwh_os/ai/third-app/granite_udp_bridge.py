#!/usr/bin/env python3
"""Bridge Hillson OS UDP prompts to a local llama-server HTTP endpoint."""

import argparse
import json
import socket
import urllib.error
import urllib.request


MAGIC = b"HAI1"
MAX_REQUEST = 512
MAX_REPLY = 1400


def ask_llama(
    api_url: str,
    model: str,
    messages: list[dict[str, str]],
    timeout: float,
) -> str:
    body = json.dumps(
        {
            "model": model,
            "messages": messages,
            "max_tokens": 256,
            "stream": False,
        },
        ensure_ascii=False,
    ).encode("utf-8")
    request = urllib.request.Request(
        api_url,
        data=body,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            payload = json.loads(response.read().decode("utf-8"))
        return str(payload["choices"][0]["message"]["content"])
    except urllib.error.HTTPError as error:
        detail = error.read(512).decode("utf-8", errors="replace")
        return f"[bridge] llama-server HTTP {error.code}: {detail}"
    except (OSError, ValueError, KeyError, IndexError) as error:
        return f"[bridge] llama-server request failed: {error}"


def utf8_limit(text: str, capacity: int) -> bytes:
    encoded = text.encode("utf-8")
    if len(encoded) <= capacity:
        return encoded
    return encoded[:capacity].decode("utf-8", errors="ignore").encode("utf-8")


def run(args: argparse.Namespace) -> None:
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((args.listen, args.port))
    print(
        f"Granite UDP bridge on {args.listen}:{args.port} -> {args.api_url}",
        flush=True,
    )
    conversations: dict[str, list[dict[str, str]]] = {}
    while True:
        packet, peer = udp.recvfrom(MAX_REQUEST)
        if len(packet) < 8 or packet[:4] != MAGIC:
            print(f"ignored invalid datagram from {peer[0]}:{peer[1]}", flush=True)
            continue
        try:
            prompt = packet[8:].decode("utf-8")
        except UnicodeDecodeError:
            print(f"ignored non-UTF-8 prompt from {peer[0]}:{peer[1]}", flush=True)
            continue
        if not prompt:
            continue
        messages = conversations.setdefault(peer[0], [])
        messages.append({"role": "user", "content": prompt})
        if len(messages) > args.history_messages:
            del messages[:-args.history_messages]
        answer = ask_llama(args.api_url, args.model, messages, args.timeout)
        if not answer.startswith("[bridge]"):
            messages.append({"role": "assistant", "content": answer})
            if len(messages) > args.history_messages:
                del messages[:-args.history_messages]
        answer_bytes = utf8_limit(answer, MAX_REPLY - 8)
        destination = (peer[0], args.reply_port)
        udp.sendto(packet[:8] + answer_bytes, destination)
        print(
            f"{peer[0]} prompt={len(packet) - 8} reply={len(answer_bytes)}",
            flush=True,
        )


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Bridge Hillson OS UDP requests to llama-server"
    )
    parser.add_argument("--listen", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=7777)
    parser.add_argument("--reply-port", type=int, default=45001)
    parser.add_argument(
        "--api-url", default="http://127.0.0.1:8080/v1/chat/completions"
    )
    parser.add_argument("--model", default="granite")
    parser.add_argument("--timeout", type=float, default=120.0)
    parser.add_argument(
        "--history-messages",
        type=int,
        default=12,
        help="maximum user/assistant messages retained per client IP",
    )
    run(parser.parse_args())


if __name__ == "__main__":
    main()
