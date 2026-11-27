#ifndef USB_MSC_H
#define USB_MSC_H
#include <stdint.h>

struct usb_interface_t;

int  usb_msc_init(uint8_t dev_addr, uint8_t ep_in, uint8_t ep_out);
int  usb_msc_read(uint32_t lba, uint8_t *buf, uint16_t nsec);
int  usb_msc_write(uint32_t lba, const uint8_t *buf, uint16_t nsec);
int  usb_msc_is_ok(void);
void usb_msc_save_log(void);
/* SCSI START_STOP_UNIT (eject) over Bulk-Only Transport. Used to switch
 * the AIC8800DC out of its virtual CD-ROM mode so it re-enumerates as a
 * WLAN device. */
int  usb_msd_eject(struct usb_interface_t *iface);
#endif
