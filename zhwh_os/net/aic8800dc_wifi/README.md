# AIC8800DC USB Wi-Fi port

This directory starts the Hillson OS port for the AIC8800DC (`a69c:88dc`).

## USB log filter

USB diagnostics are kept in the normal ring by default. For a focused AIC
capture, select the device-specific filter before calling
`usb_log_snapshot()`/`usb_log_flush_udp()`:

```c
#include <usb_log.h>
usb_log_set_filter(USB_LOG_FILTER_AIC8800DC);
```

The other values are `USB_LOG_FILTER_ALL` (default) and
`USB_LOG_FILTER_RTL8188`. `usb_log_clear()` clears all three buffers.
The current code matches and records a vendor-specific USB interface with bulk
IN/OUT endpoints. It provides synchronous bulk transfers, a builder for the
upstream `DBG_MEM_BLOCK_WRITE_REQ` and `DBG_START_APP_REQ` USB configuration frames, a bounded parser for
configuration response frames, and a validated config-frame send entry point.
`aic8800dc_upload_firmware()` now loads a selected, address-backed firmware
asset and sends it in 512-byte configuration frames, checking each
`DBG_MEM_BLOCK_WRITE_CFM`. `aic8800dc_start_firmware()` sends
`DBG_START_APP_REQ` and checks `DBG_START_APP_CFM`.
Firmware files are carried in the Multiboot2 image and can be read from RAMFS
through the VFS loader. USB probe now reads the ROM sub-version, selects the
matching IPC FMAC patch for revisions 0/1, uploads it, uploads the LMAC RF
firmware, and sends the start command. The U02 IPC path also uploads the patch
table description and address/value pairs. Other patch-table and RF variants
remain pending.
Wi-Fi
service is not registered; scan/connect/disconnect return `-ENOSYS` while a
matching adapter is present.

The driver exports the firmware names and upstream load addresses through
`aic8800dc_firmware_parts()`. Entries with the same address are alternatives
selected by chip revision and IPC mode; they are not all uploaded together.

The supplied Linux driver is not a portable USB-only implementation. It splits
the device across a firmware-loader module and a cfg80211 driver, and the latter
uses Linux workqueues, URBs, skb/netdev, firmware APIs, and a large IPC/MAC
implementation. The Hillson port has basic synchronous bulk I/O and runtime
firmware loading, but still lacks the response-confirmation flow, firmware
selection/boot handshake, and the radio IPC/MAC implementation needed to
initialize the adapter safely.

Firmware files copied from `F:/aic8800-modern-kernel-master/fw/aic8800DC/`:

- `aic_userconfig_8800dc.txt`
- `fmacfw_patch_8800dc.bin`
- `fmacfw_patch_8800dc_u02.bin`
- `fmacfw_patch_8800dc_ipc.bin`
- `fmacfw_patch_8800dc_ipc_u02.bin`
- `fmacfw_patch_tbl_8800dc_u02.bin`
- `fmacfw_patch_tbl_8800dc_ipc_u02.bin`
- `fmacfw_rf_patch_8800dc.bin`
- `lmacfw_rf_8800dc.bin`

The `fw/` files are data assets, not compiled into the kernel. Their selection
depends on chip revision and IPC mode, as implemented in the supplied Linux
`aicwf_compat_8800dc.c`. The source driver's license is included as `LICENSE`;
preserve it and the upstream notices when extending this port.

Next required work is to implement matching requests with their confirmations,
port DC firmware selection/upload and the `DBG_START_APP` boot handshake, then
implement the AIC firmware IPC and adapt Ethernet RX/TX to `net_device_t`. USB
mass-storage mode switching (`a69c:5721`) is not implemented by this driver.
