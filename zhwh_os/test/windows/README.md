# Windows-side long-run tests

`longrun_server.py` is the Windows peer for `../longrun/longrun.elf`.

Example:

```powershell
py -3 .\longrun_server.py --listen 0.0.0.0 --port 46000 --log .\longrun_server.log
```

Allow the selected UDP port through Windows Firewall on the test network only.
The script uses only Python's standard library.  It validates the fixed packet
format and checksum before echoing, and writes periodic counters to the log.
