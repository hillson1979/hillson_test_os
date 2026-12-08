# HillsonOS long-run network stability test

This test is intentionally small and bounded per iteration.  The OS ELF sends
fixed-size UDP datagrams, waits for an acknowledgement, verifies the sequence
and checksum, and yields between iterations.  It is suitable for a multi-day
run without requiring a large userspace buffer.

## Windows host

Run from the repository root on the Windows machine:

```powershell
py -3 zhwh_os\test\windows\longrun_server.py --listen 0.0.0.0 --port 46000 --log longrun_server.log
```

The server replies to every valid packet and records packets, bytes, sequence
gaps, malformed packets, and uptime.  `--max-packets` can be used for a short
smoke test; by default it runs until Ctrl-C.

## HillsonOS

After building and copying `longrun.elf` into `/boot`, run it from the OS
terminal with:

```text
exec /longrun.elf <windows-ip> 46000 72
```

The third argument is the duration in hours; `72` is three days.  The ELF
prints a heartbeat every 60 seconds and exits with a non-zero status if it
observes a send, receive, timeout, sequence, or checksum error.

The test is deliberately UDP request/response rather than an unbounded flood:
it exercises transmit, receive, checksum, scheduling, and long-duration state
without filling the OS network queues.  Use `--interval-ms` on the Windows
server only for logging/monitoring; packet pacing is controlled by the ELF.
