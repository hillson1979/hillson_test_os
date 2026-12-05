# Granite network bridge

HillsonOS currently exposes UDP networking to user space but no TCP socket or
TLS client. This Python bridge runs on the same LAN host as `llama-server`:
the remote `llama.cpp` server loads and runs the existing Granite GGUF model,
while the bridge forwards HillsonOS UDP requests to its local OpenAI-compatible
HTTP endpoint. No Python runtime or cloud API is involved.

Start the remote model server (adjust the GGUF path and hardware options):

```sh
llama-server -m /path/to/granite.gguf --host 127.0.0.1 --port 8080 --alias granite
```

On the Windows llama.cpp host, run the included bridge in a second PowerShell
window while `llama-server` is running. It only uses the Python standard
library:

```powershell
python .\granite_udp_bridge.py
```

Allow inbound UDP port 7777 in Windows Firewall for the Private network. The
llama server should remain on `127.0.0.1:8080`; only the UDP bridge listens on
the LAN.

Optionally set `GRANITE_API_URL` and `GRANITE_MODEL` if the local server uses a
different endpoint or model alias. In the HillsonOS AI window, set the bridge
host's LAN IPv4 address and ask a question:

```text
api server 192.168.1.20
ask Summarize the Granite model's purpose.
```

The bridge listens on UDP port 7777 and sends replies to the OS's UDP port
45001. The compact protocol is `HAI1`, a four-byte request ID, then UTF-8
prompt bytes; replies echo the eight-byte header followed by a UTF-8 answer.
Prompts are limited to 504 bytes and replies to one 1400-byte datagram. This
bridge has no authentication or encryption: use only on a trusted LAN, do not
expose UDP 7777 publicly, and keep `llama-server` bound to loopback.
