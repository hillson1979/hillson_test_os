#!/usr/bin/env python3
"""Windows UDP bridge from HillsonOS to the DeepSeek OpenAI-compatible API."""
import argparse
import json
import os
import socket
import urllib.request

MAGIC = b"HAI1"

def ask(url, model, api_key, prompt, timeout):
    body = json.dumps({"model": model, "messages": [
        {"role": "user", "content": prompt}], "stream": False}).encode()
    req = urllib.request.Request(url, body, {
        "Content-Type": "application/json",
        "Authorization": "Bearer " + api_key,
    })
    with urllib.request.urlopen(req, timeout=timeout) as response:
        data = json.loads(response.read().decode("utf-8"))
    return str(data["choices"][0]["message"]["content"])

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--listen", default="0.0.0.0")
    p.add_argument("--port", type=int, default=7778)
    p.add_argument("--api-url", default="https://api.deepseek.com/chat/completions")
    p.add_argument("--model", default="deepseek-v4-pro[1m]")
    p.add_argument("--timeout", type=float, default=180.0)
    args = p.parse_args()
    key = os.environ.get("DEEPSEEK_API_KEY")
    if not key:
        raise SystemExit("Set DEEPSEEK_API_KEY before starting the bridge")
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((args.listen, args.port))
    print(f"DeepSeek bridge listening on {args.listen}:{args.port}", flush=True)
    while True:
        packet, peer = udp.recvfrom(512)
        if len(packet) < 9 or packet[:4] != MAGIC:
            continue
        try:
            prompt = packet[8:].decode("utf-8")
            answer = ask(args.api_url, args.model, key, prompt, args.timeout)
        except Exception as exc:
            answer = "[deepseek bridge] request failed: " + str(exc)
        payload = answer.encode("utf-8")[:1392]
        udp.sendto(packet[:8] + payload, peer)
        print(f"{peer[0]}:{peer[1]} prompt={len(packet)-8} reply={len(payload)}", flush=True)

if __name__ == "__main__":
    main()
