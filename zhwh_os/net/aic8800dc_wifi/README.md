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
IN/OUT endpoints. It provides synchronous bulk transfers, builders for the
upstream `DBG_MEM_READ_REQ`, `DBG_MEM_WRITE_REQ`, `DBG_MEM_BLOCK_WRITE_REQ`,
`DBG_MEM_MASK_WRITE_REQ` and `DBG_START_APP_REQ` USB configuration frames, a
bounded parser for configuration response frames, and a validated config-frame
send entry point.

The dongle first enumerates as a virtual CD-ROM (`a69c:5721`). The
xHCI async enumeration state machine detects it and sends a SCSI
`START_STOP_UNIT` eject over Bulk-Only Transport (same as the upstream
udev `eject` rule) before the boot-time MSC disable would drop the
device. The chip re-enumerates as `a69c:88dc`, the port CSC handler
re-enumerates it, and the deferred Wi-Fi probe (`xhci_probe_deferred_wifi`)
registers it with the driver; the firmware boot sequence itself runs on
the first explicit Wi-Fi action (`aic8800dc_wifi_start()` from
`SYS_WIFI_SCAN`). `usb_msd_eject()` (in `usb_msd.c`) is reused by the
legacy USB dispatcher path as well.

The probe runs the upstream 8800DC boot sequence from `aic8800_fdrv`
(`aic8800dc_boot.c`), in upstream call order, and it has been verified
end-to-end on physical hardware (a69c:88dc, chip_id=7/sub_id=1 U02):


1. `aicwf_usb_config` — USB tuning registers when the ROM reports the
   pre-configuration signature (`mem[0x40200024] & 0xffff == 0x119`).
2. `system_config_8800dc` — ROM/version identification: `chip_id` from
   `mem[0x40500000] >> 16`, `chip_mcu_id` from bit 25 (cache enable write to
   `0x40100020`), `chip_sub_id` from `mem[0x00000020]`; then the syscfg
   writes (`0x40500010`), the VRF_DCDC masked PMIC table and, for
   `chip_sub_id == 0`, the u01 masked table.
3. `aicwf_plat_patch_load_8800dc` (normal mode) — FMAC patch upload to
   `0x00180000`, selected by ROM sub-version: `fmacfw_patch_8800dc.bin`
   (sub 0) or `fmacfw_patch_8800dc_u02.bin` (sub 1).
4. `aicwf_patch_config_8800dc` — reads the config bases the ROM exposes at
   `0x10164` and applies the wifisetting patches, uploads the LDPC/AGC/TX-gain
   tables, then for sub 0 writes the jump table and function patches, or for
   sub != 0 applies the U02 patch table file.
5. `rwnx_plat_userconfig_load_8800dc` — loads and parses
   `aic_userconfig_8800dc.txt` (host-side; the values are consumed by the
   future RF init IPC phase).
6. `wdt_config` — masked write to `0x4010300c` when `chip_sub_id < 2`.
7. `start_from_bootrom` — verifies `mem[0x00150000]` is readable and sends
   `DBG_START_APP_REQ(0x00150000, HOST_START_APP_DUMMY)`. Normal mode boots
   the ROM LMAC firmware; `lmacfw_rf_8800dc.bin` is only uploaded and started
   with `HOST_START_APP_AUTO` in upstream RF test mode, which is not ported.

The large boot tables (`ldpc_cfg_ram`, `agc_cfg_ram`, `txgain_map`) are
generated verbatim from the upstream `aicwf_compat_8800dc.c` by
`tools/extract_boot_tables.py` into `aic8800dc_boot_tables.c`; regenerate
after updating `upstream/`.

Firmware delivery keeps the port's own mechanism: binaries are embedded in the
kernel image and can also be read from RAMFS through the VFS loader
(`aic8800dc_firmware.c`). The `_ipc` firmware variants remain embedded for
reference; the boot path selects the non-IPC names, matching the shipped
driver configuration (`CONFIG_FOR_IPCAM = n`). Bluetooth firmware loading is
not integrated.

Wi-Fi scan is implemented as a full-MAC operation (`aic8800dc_scan.c`),
ported from the upstream wext path (`aicwf_set_scan` /
`rwnx_send_scanu_req`): the first scan brings the STA VIF up exactly like
the first upstream `rwnx_open()` (`MM_START_REQ` with a zeroed phy_cfg —
the upstream fork never fills `rwnx_hw->phy.cfg` — then `MM_ADD_IF_REQ`
with the efuse MAC address), sends `SCANU_START_REQ` over the msg pipe
and collects the `SCANU_START_CFM_ADDTIONAL` /
`SCANU_RESULT_IND` (beacon and probe-response frames) /
`SCANU_START_CFM` stream. Request structs replicate the upstream
host-side natural alignment byte for byte. Results are deduplicated by
BSSID and exposed through `aic8800dc_scan_result_get()` for the connect
path. Connect, disconnect and status syscalls select AIC when it is present.

The driver exports the firmware names and upstream load addresses through
`aic8800dc_firmware_parts()`. Entries with the same address are alternatives
selected by chip revision and IPC mode; they are not all uploaded together.

The supplied Linux driver is not a portable USB-only implementation. It splits
the device across a firmware-loader module and a cfg80211 driver, and the latter
uses Linux workqueues, URBs, skb/netdev, firmware APIs, and a large IPC/MAC
implementation. The Hillson port replaces those dependencies with synchronous
USB I/O, embedded firmware, command confirmations, scan/association IPC and
an initial WPA2 supplicant. General network data polling is still pending.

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

The `fw/` files are embedded data assets in the kernel image. Their selection
depends on chip revision and IPC mode, as implemented in the supplied Linux
`aicwf_compat_8800dc.c`. The source driver's license is included as `LICENSE`;
preserve it and the upstream notices when extending this port.

The connect syscall selects the strongest matching scan entry, sends
`SM_CONNECT_REQ`, and waits for `SM_CONNECT_IND` matching the VIF and BSSID.
Open AP association and WPA2-PSK/CCMP initial four-way handshake are implemented
for hardware testing. WPA2 validates AP capabilities, derives PMK/PTK, exchanges
EAPOL over the first USB bulk pair, verifies MIC/ANonce/replay/RSN, unwraps GTK,
installs PTK/GTK with MM_KEY_ADD, sends M4 and authorizes the controlled port.
The password must be 8-63 bytes; WEP, WPA1/TKIP, enterprise, SAE and mandatory
PMF are rejected. A CPU with RDRAND is required for secure SNonce generation.
No passwords, PMK, PTK or GTK are logged; temporary secrets are erased.

After association, the driver registers `wlan1` with the kernel network stack,
submits a persistent asynchronous data-IN transfer, deaggregates the 4-byte
aligned USB RX stream, and delivers Ethernet MSDUs (or converts uploaded
802.11/LLC data frames) through `net_rx_packet`. Ethernet TX is wrapped in the
full-MAC host descriptor and sent on the data OUT endpoint. DHCP Discover,
Offer, Request and ACK handling configures the local address, netmask and
gateway; the bounded wait continues polling USB RX while DHCP is active.
On-device USB_AI.LOG testing has confirmed WPA2 association and DHCP
Discover/Offer/Request/ACK, with address 192.168.0.100 assigned in that test.
General LAN/Internet traffic still requires on-device validation.
Background disconnect indications and periodic GTK rekey are not
serviced yet, so status is the last observed link state.

Desktop terminal traffic checks (rebuild both kernel and desktop):

```text
udp_send 192.168.0.101 9999 ok
net.use wlan1
ping 192.168.0.101
ping 1.1.1.1
```

`udp_send` selects `wlan1`, accepts an IPv4 destination, port 1..65535 and
1..1472 message bytes, and keeps that interface selected for later commands.
The rest of the command line is sent as the message, including internal spaces,
without an added newline. Its success message means the local send returned
success; confirm `ok` at the UDP server to establish delivery. `net.use auto`
restores automatic interface selection. Existing `net.send` also uses the
selected interface. AIC receive polling runs during IP output's ARP wait so
target/gateway MAC resolution can complete before sending the IP packet.
Ping replies currently appear as `[net] Ping reply received` in the kernel
log. Test the actual DHCP gateway before an Internet IP; failure to receive
ICMP alone does not establish that all Internet traffic is blocked. These
commands do not test DNS or HTTP/TCP, and a LAN UDP success is not an Internet
connectivity test.

Hardware bring-up notes (all discovered during on-machine testing):
- The chip's virtual CD-ROM (5721) refuses bulk commands until it sees the
  `GetMaxLUN` class request; `usb_msd_eject()` sends it before the TUR poll.
- Config frames go over the SECOND bulk endpoint pair (OUT 0x02 / IN 0x82,
  the upstream "msg pipe"), not the data pair 0x01/0x81.
- Host->FW frames carry a 4-byte dummy word between the USB header and the
  lmac_msg header; FW->host e2a messages carry a 4-byte pattern word between
  the message header and the parameters. The USB type byte on the wire is
  0x11.
- The mem-write/mask-write CFMs echo {memaddr, memdata} rather than a status
  word; only block-write and start-app CFMs carry a real status.
- xHCI endpoint contexts must be configured after SET_CONFIGURATION (USB2
  ordering), and the Configure EP input-context buffer needs dci+3 contexts.
