#ifndef KERNEL_AIC8800DC_WIFI_H
#define KERNEL_AIC8800DC_WIFI_H

#include <stdint.h>

struct usb_dev_t;
struct usb_interface_t;

#define AIC8800DC_USB_VENDOR_ID  0xA69C
#define AIC8800DC_USB_PRODUCT_ID 0x88DC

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

int aic8800dc_usb_match(const struct usb_dev_t *usb);
int aic8800dc_usb_probe(struct usb_interface_t *iface);
void aic8800dc_usb_remove(struct usb_dev_t *usb);
int aic8800dc_usb_bulk_read(void *buffer, uint32_t length);
int aic8800dc_usb_bulk_write(const void *buffer, uint32_t length);
int aic8800dc_wifi_status(void);
int aic8800dc_wifi_scan(void);
int aic8800dc_wifi_connect(const char *ssid, const char *password);
int aic8800dc_wifi_disconnect(void);

#endif
