# Hillson OS printer driver layer

This directory contains the transport-independent printer API.  It validates
and serializes jobs, while protocol backends own the network connection and
remote acknowledgement.

Model-specific settings live below this directory.  The currently supported
model description is in `hp_laserjet_mfp_m30w/`; protocol-independent code
must remain in `printer.c` and `printer.h`.

The Windows endpoint shown for the HP LaserJet MFP M30w,
`http://192.168.0.107:3911/`, is a WSD/HTTP endpoint.  Port 3911 alone does not
identify a raw-print protocol, and sending a plain HTTP POST to `/` is not a
safe implementation of WSD printing.  Hillson OS currently exposes UDP
sockets only; `tcp_output()` constructs individual packets but is not a TCP
connection API.  Consequently this driver deliberately reports
`PRINTER_ERR_TRANSPORT_UNAVAILABLE` until a stateful TCP plus WSD/IPP or
JetDirect backend is registered with `printer_set_transport()`.

Typical initialization:

```c
struct printer_endpoint hp = {
    "NPI4FE5DA (HP LaserJet MFP M30w)",
    "192.168.0.107",
    "/",
    3911
};

printer_init();
printer_configure(&hp);
```

`printer_submit()` accepts already rendered PCLm, PCL5, PCL6, PDF, or opaque
document bytes.  A backend must return success only after all bytes have been
accepted and the protocol response has been checked.  `printer_print_pcl5_test_page()`
is useful only if the selected backend and printer queue advertise PCL5.

Recommended next step: implement a reusable stateful TCP client, then probe
the printer for `_ipp._tcp`/IPP Everywhere or port 9100 before choosing a
backend.  For this specific PCLm-S model, IPP capability discovery is safer
than assuming PCL5 support.
