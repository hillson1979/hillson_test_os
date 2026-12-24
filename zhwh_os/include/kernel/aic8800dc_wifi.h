#ifndef KERNEL_AIC8800DC_WIFI_H
#define KERNEL_AIC8800DC_WIFI_H

#include <stdint.h>

struct usb_dev_t;
struct usb_interface_t;

#define AIC8800DC_USB_VENDOR_ID  0xA69C
#define AIC8800DC_USB_PRODUCT_ID 0x88DC
/* Initial mass-storage (virtual CD-ROM) mode; ejected to switch to WLAN. */
#define AIC8800DC_USB_STORAGE_PRODUCT_ID 0x5721

/* Upstream reg_access.h / lmac_msg.h constants for the 8800DC boot path. */
#define AIC8800DC_ROM_FMAC_PATCH_ADDR 0x00180000u
#define AIC8800DC_RAM_LMAC_FW_ADDR    0x00150000u
#define AIC8800DC_HOST_START_APP_AUTO  1u
#define AIC8800DC_HOST_START_APP_DUMMY 5u

/* USB configuration-frame type byte (upstream usb_type enum).  Host->FW
 * frames go out with CFG_TX/CFG_CMD_RSP (0x11); FW->host confirmations
 * and indications arrive as CFG_CMD_RSP (0x11) or CFG_DATA_CFM (0x12). */
#define AIC8800DC_USB_TYPE_CFG         0x10u
#define AIC8800DC_USB_TYPE_CFG_TX      0x11u
#define AIC8800DC_USB_TYPE_CFG_CFM     0x11u
#define AIC8800DC_USB_TYPE_CFG_DATA_CFM 0x12u

enum aic8800dc_state {
    AIC8800DC_ABSENT = 0,
    AIC8800DC_DETECTED,
    AIC8800DC_UNSUPPORTED,
};

struct aic8800dc_firmware_part {
    const char *name;
    uint32_t load_address;
};

const struct aic8800dc_firmware_part *aic8800dc_firmware_parts(uint32_t *count);
int aic8800dc_firmware_load(const char *name, void **data, uint32_t *size);
void aic8800dc_firmware_release(void *data);

/* Build an upstream-compatible USB configuration frame for one 512-byte
 * DBG_MEM_BLOCK_WRITE_REQ. The frame is not transmitted by this function. */
int aic8800dc_build_mem_write_frame(uint32_t address, const void *data,
                                    uint32_t length, void *frame,
                                    uint32_t frame_capacity, uint32_t *frame_size);
/* Build a single-word DBG_MEM_WRITE_REQ frame. */
int aic8800dc_build_mem_write32_frame(uint32_t address, uint32_t value,
                                      void *frame, uint32_t frame_capacity,
                                      uint32_t *frame_size);
/* Build a DBG_MEM_MASK_WRITE_REQ frame: mem = (mem & ~mask) | (value & mask). */
int aic8800dc_build_mem_mask_write_frame(uint32_t address, uint32_t mask,
                                         uint32_t value, void *frame,
                                         uint32_t frame_capacity,
                                         uint32_t *frame_size);
int aic8800dc_build_start_app_frame(uint32_t boot_address, uint32_t boot_type,
                                    void *frame, uint32_t frame_capacity,
                                    uint32_t *frame_size);
int aic8800dc_parse_config_frame(const void *frame, uint32_t frame_size,
                                 uint8_t expected_type, const void **payload,
                                 uint32_t *payload_size);
int aic8800dc_parse_debug_confirmation(const void *frame, uint32_t frame_size,
                                       uint16_t expected_id,
                                       uint32_t *status);
int aic8800dc_usb_send_config_frame(const void *frame, uint32_t frame_size);
int aic8800dc_upload_firmware(const char *name);
int aic8800dc_start_firmware(uint32_t boot_address, uint32_t boot_type);

/* Generic host->fw message: builds a config frame (dummy word + lmac_msg)
 * and performs one request/confirmation round trip over the msg pipe. */
int aic8800dc_build_msg_frame(uint16_t id, uint16_t dest_id, uint16_t src_id,
                              const void *param, uint32_t param_len,
                              void *frame, uint32_t frame_capacity,
                              uint32_t *frame_size);
int aic8800dc_send_msg_request(const void *frame, uint32_t frame_size,
                               uint16_t confirmation_id, void *confirmation,
                               uint32_t confirmation_capacity,
                               uint32_t *confirmation_size);

/* Post-boot handshake over the MM task: stack start, fw version, RF
 * init (txpwr level/ofst, RF config tables, calibration) and the MAC
 * address. Runs after the LMAC firmware has been started. */
int aic8800dc_post_boot_handshake(void);
/* MAC address read from efuse by the handshake. */
int aic8800dc_mac_addr_get(uint8_t mac[6]);

/* Debug-memory helpers, one USB round-trip each (request + confirmation). */
int aic8800dc_mem_read(uint32_t address, uint32_t *value);
int aic8800dc_mem_write32(uint32_t address, uint32_t value);
int aic8800dc_mem_mask_write(uint32_t address, uint32_t mask, uint32_t value);
/* One DBG_MEM_BLOCK_WRITE_REQ of up to 512 bytes. */
int aic8800dc_mem_block_write(uint32_t address, const void *data,
                              uint32_t length);

/* Firmware boot sequence, ported from the upstream aic8800_fdrv 8800DC
 * path (rwnx_ic_system_init): USB config -> system config -> FMAC patch ->
 * patch table -> userconfig -> WDT -> start app. */
int aic8800dc_boot_sequence(void);
/* Chip revision information read during system config, for the IPC phase. */
int aic8800dc_chip_ids(uint8_t *chip_id, uint8_t *chip_sub_id,
                       uint8_t *chip_mcu_id);

/* Parsed aic_userconfig_8800dc.txt, consumed by the RF init IPC phase.
 * Field names mirror the upstream userconfig_info_t. */
struct aic8800dc_userconfig {
    struct {
        uint8_t enable;
        uint8_t pwrlvl_11b_11ag_2g4[12];
        uint8_t pwrlvl_11n_11ac_2g4[10];
        uint8_t pwrlvl_11ax_2g4[12];
    } txpwr_lvl_v2;
    struct {
        uint8_t loss_enable;
        uint8_t loss_value;
    } txpwr_loss;
    struct {
        uint8_t enable;
        uint8_t chan_1_4;
        uint8_t chan_5_9;
        uint8_t chan_10_13;
        uint8_t chan_36_64;
        uint8_t chan_100_120;
        uint8_t chan_122_140;
        uint8_t chan_142_165;
    } txpwr_ofst;
    struct {
        uint8_t enable;
        uint8_t xtal_cap;
        uint8_t xtal_cap_fine;
    } xtal_cap;
};
int aic8800dc_userconfig_load(void);
const struct aic8800dc_userconfig *aic8800dc_userconfig_get(void);

int aic8800dc_usb_match(const struct usb_dev_t *usb);
int aic8800dc_usb_register(struct usb_interface_t *iface);
int aic8800dc_usb_probe(struct usb_interface_t *iface);
int aic8800dc_wifi_start(void);
void aic8800dc_usb_remove(struct usb_dev_t *usb);
int aic8800dc_usb_bulk_read(void *buffer, uint32_t length);
int aic8800dc_usb_event_read(void *buffer, uint32_t length);
void aic8800dc_usb_events_clear(void);
int aic8800dc_usb_bulk_write(const void *buffer, uint32_t length);
int aic8800dc_usb_data_read(void *buffer, uint32_t length);
int aic8800dc_usb_data_read_start(void *buffer, uint32_t length);
int aic8800dc_usb_data_read_poll(void);
int aic8800dc_usb_data_read_stop(void);
int aic8800dc_usb_data_write(const void *buffer, uint32_t length);
/* Runtime network TX uses a persistent, asynchronously-polled transfer so a
 * userspace send syscall never waits inside xHCI with the desktop suspended. */
int aic8800dc_usb_data_write_start(const void *buffer, uint32_t length);
int aic8800dc_usb_data_write_poll(void);
int aic8800dc_wifi_status(void);
/* True once the firmware boot sequence and post-boot handshake are done. */
int aic8800dc_wifi_ready(void);
void aic8800dc_wifi_poll(void);
/* Non-blocking runtime TX diagnostics used by network syscalls. */
int aic8800dc_tx_queue_depth(void);
int aic8800dc_tx_error(void);

/* One Wi-Fi network found by aic8800dc_wifi_scan(). */
struct aic8800dc_scan_result {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint16_t freq;
    int8_t rssi;
    uint8_t rsn;
    uint8_t privacy;
    uint8_t rsn_len;
    uint8_t rsn_ie[64];
};
/* Full-MAC scan: MM_START + MM_ADD_IF (first call), SCANU_START_REQ and
 * result collection.  Returns the number of networks found. */
int aic8800dc_wifi_scan(void);
/* Snapshot of the last scan, for wifi_connect(). */
const struct aic8800dc_scan_result *aic8800dc_scan_result_get(uint32_t *count);
int aic8800dc_wifi_connect(const char *ssid, const char *password);
int aic8800dc_wifi_disconnect(void);
/* Connection state uses the existing Wi-Fi syscall ABI: ready=2,
 * associating=6, connected=8, failed=9. Device status remains separate. */
int aic8800dc_connection_status(void);
void aic8800dc_connection_reset(void);
int aic8800dc_wpa2_prepare(const struct aic8800dc_scan_result *target,
                           const char *password, uint8_t rsn_ie[22]);
int aic8800dc_wpa2_handshake(uint8_t vif, uint8_t sta);
void aic8800dc_wpa2_clear(void);

#endif
