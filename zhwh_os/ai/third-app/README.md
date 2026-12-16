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

For the remote Agent/eBPF telemetry file, run a second Windows console and
allow inbound UDP 7778 on the Windows Private network firewall profile:

```powershell
python .\remote_log.py --log .\remote_ai.log
```

The sink listens on UDP 7778 and appends each datagram to `remote_ai.log`.
`ai agent ebpf` runs the user module's verifier/interpreter test on synthetic
events, drains actual kernel syscall-entry samples, and sends a summary to this
file. The same sampling runs automatically every 10 minutes while the desktop
is active and a bridge address has been configured. The kernel module in
`zhwh_os/ebpf` queues bounded syscall entry events; it does not execute
arbitrary bytecode in kernel mode.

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

From the desktop terminal, the remote-backed Agent is available directly:

```text
ai agent server 192.168.1.20
ai agent ask Read this machine's current total, free, and used memory pages.
```

In the AI window, `ask TEXT` enters `ask>` conversation mode until `exit`.
For live OS facts, Granite can request the allowlisted `system_status` and
`memory_check` agents. Hillson OS executes those read-only C callbacks and
sends their result back through the same UDP conversation so Granite can
explain it. Arbitrary shell commands, file writes, and raw syscalls are not
exposed to the model.

The bridge listens on UDP port 7777 and sends replies to the OS's UDP port
45001. The compact protocol is `HAI1`, a four-byte request ID, then UTF-8
prompt bytes; replies echo the eight-byte header followed by a UTF-8 answer.
Prompts are limited to 504 bytes and replies to one 1400-byte datagram. This
bridge has no authentication or encryption: use only on a trusted LAN, do not
expose UDP 7777 publicly, and keep `llama-server` bound to loopback.
