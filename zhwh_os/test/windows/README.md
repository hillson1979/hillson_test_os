# Windows-side long-run tests

`longrun_server.py` is the Windows peer for `../longrun/longrun.elf`.

Example:

```powershell
py -3 .\longrun_server.py --listen 0.0.0.0 --port 46000 --log .\longrun_server.log
```

Allow the selected UDP port through Windows Firewall on the test network only.
The script uses only Python's standard library.  It validates the fixed packet
format and checksum before echoing, and writes periodic counters to the log.

## Desktop UDP echo-server client

Start the non-blocking server in the HillsonOS desktop terminal:

```text
udp server start 46000
```

Then send test datagrams from Windows (replace the address with the one shown
by `ifconfig` in HillsonOS):

```powershell
py -3 .\udp_client.py -h 192.168.1.50 --port 46000 hello --count 5
```

Use `udp server status` to inspect counters and `udp server stop` to release
the port.  The terminal remains interactive while the server is running.
