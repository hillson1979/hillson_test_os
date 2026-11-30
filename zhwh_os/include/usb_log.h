#ifndef USB_LOG_H
#define USB_LOG_H
void usb_log_clear(void);
void usb_log_append(const char *s);
void usb_log_set_console(int enabled);
int  usb_log_get_console(void);
void usb_log_snapshot(void);
void *usb_log_get_buf(void);
int  usb_log_get_size(void);
/* Select which USB diagnostics are exported by usb_log_snapshot(). */
enum usb_log_filter {
    USB_LOG_FILTER_ALL = 0,
    USB_LOG_FILTER_RTL8188 = 1,
    USB_LOG_FILTER_AIC8800DC = 2
};
void usb_log_set_filter(int filter);
int  usb_log_get_filter(void);
void ai_log_write(const char *text, int length);
void ai_log_snapshot(void);
void *ai_log_get_buf(void);
int  ai_log_get_size(void);
#endif
