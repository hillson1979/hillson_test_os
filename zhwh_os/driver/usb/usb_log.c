/**
 * @file usb_log.c
 * @brief USB环形日志缓冲 — USB printk输出专用
 */
#include <string.h>
#include <stdarg.h>
#include <kernel/hillsonos.h>
#include <usb_log.h>
#include <mm/kheap.h>
#include <net.h>

#define USB_LOG_SZ 65536
static char  usb_buf[USB_LOG_SZ];
static int   usb_w = 0;
static char  usb_snap[USB_LOG_SZ];
static int   usb_snap_len = 0;
/* Temporary focused capture: keep RTL8188 diagnostics independent from the
 * noisy shared USB ring so initialization through connect fits in the file. */
static char  rtl8188_buf[USB_LOG_SZ];
static int   rtl8188_w = 0;
static char  aic8800dc_buf[USB_LOG_SZ];
static int   aic8800dc_w = 0;
static char  ai_buf[USB_LOG_SZ];
static int   ai_w = 0;
static char  ai_snap[USB_LOG_SZ];
static int   ai_snap_len = 0;
static int   usb_log_filter = USB_LOG_FILTER_ALL;
/* Keep USB probe diagnostics visible on the serial console while drivers
 * such as RTL8188EUS are being brought up. */
static int   usb_console_enabled = 1;

static int usb_log_contains(const char *text, int text_len,
                            const char *needle)
{
    int i;
    int j;

    if (!text || !needle || text_len <= 0 || needle[0] == '\0')
        return 0;
    for (i = 0; i < text_len; i++) {
        for (j = 0; needle[j] != '\0' && i + j < text_len; j++) {
            if (text[i + j] != needle[j])
                break;
        }
        if (needle[j] == '\0')
            return 1;
    }
    return 0;
}

void usb_log_write(const char *s, int len) {
    if (len <= 0) return;
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];

        /* This ring is exported as a plain-text diagnostic log.  Never let
         * binary/invalid bytes (for example stale DMA contents) turn the
         * remainder of USB.LOG into mojibake or terminal control sequences.
         * Preserve the text line separators and tabs used by printk. */
        if (c >= 0x80 || (c < 0x20 && c != '\n' && c != '\r' && c != '\t'))
            c = '?';
        usb_buf[usb_w % USB_LOG_SZ] = (char)c;
        usb_w++;
    }
}

void usb_log_snapshot(void) {
    char *source = usb_buf;
    int write_pos = usb_w;
    if (usb_log_filter == USB_LOG_FILTER_RTL8188) {
        source = rtl8188_buf;
        write_pos = rtl8188_w;
    } else if (usb_log_filter == USB_LOG_FILTER_AIC8800DC) {
        source = aic8800dc_buf;
        write_pos = aic8800dc_w;
    }
    int total = (write_pos < USB_LOG_SZ) ? write_pos : USB_LOG_SZ;
    int start = (write_pos < USB_LOG_SZ) ? 0 : (write_pos % USB_LOG_SZ);
    usb_snap_len = total;
    for (int i = 0; i < total; i++)
        usb_snap[i] = source[(start + i) % USB_LOG_SZ];

    /* Preserve the complete ring contents for diagnostics export. */
    /* Reserve one byte for the terminator when the ring is full. */
    if (usb_snap_len >= USB_LOG_SZ)
        usb_snap_len = USB_LOG_SZ - 1;
    usb_snap[usb_snap_len] = 0;
}

void *usb_log_get_buf(void) { return usb_snap; }
int   usb_log_get_size(void) { return usb_snap_len; }
void  usb_log_clear(void) { usb_w = 0; rtl8188_w = 0; aic8800dc_w = 0; }
void  usb_log_append(const char *s) { if(s) usb_log_write(s, strlen(s)); }
void usb_log_set_console(int enabled) { usb_console_enabled = enabled ? 1 : 0; }
int  usb_log_get_console(void) { return usb_console_enabled; }
void usb_log_set_filter(int filter) {
    if (filter < USB_LOG_FILTER_ALL || filter > USB_LOG_FILTER_AIC8800DC)
        filter = USB_LOG_FILTER_ALL;
    usb_log_filter = filter;
}
int usb_log_get_filter(void) { return usb_log_filter; }

void ai_log_write(const char *text, int length)
{
    if (!text || length <= 0)
        return;
    for (int i = 0; i < length; i++)
        ai_buf[ai_w++ % USB_LOG_SZ] = text[i];
}

void ai_log_snapshot(void)
{
    int total = ai_w < USB_LOG_SZ ? ai_w : USB_LOG_SZ;
    int start = ai_w < USB_LOG_SZ ? 0 : ai_w % USB_LOG_SZ;
    ai_snap_len = total < USB_LOG_SZ ? total : USB_LOG_SZ - 1;
    for (int i = 0; i < ai_snap_len; i++)
        ai_snap[i] = ai_buf[(start + i) % USB_LOG_SZ];
    ai_snap[ai_snap_len] = '\0';
}

void *ai_log_get_buf(void) { return ai_snap; }
int ai_log_get_size(void) { return ai_snap_len; }

net_device_t *usb_net_dev = NULL;
void usb_printk_set_dev(net_device_t *d) {
    usb_net_dev = d;
    printf("[usb_log] dev set: %s\n", d ? d->name : "NULL");
}

extern void kernel_usb_status_line(const char *stage, const char *detail);

static char usb_screen_line[256];
static int usb_screen_line_len;

static void usb_log_write_screen_lines(const char *text, int length)
{
    int i;

    if (!text || length <= 0)
        return;
    for (i = 0; i < length; i++) {
        char c = text[i];
        if (c == '\r')
            continue;
        if (c == '\n') {
            if (usb_screen_line_len > 0) {
                usb_screen_line[usb_screen_line_len] = 0;
                kernel_usb_status_line("kernel", usb_screen_line);
                usb_screen_line_len = 0;
            }
            continue;
        }
        if (usb_screen_line_len < (int)sizeof(usb_screen_line) - 1)
            usb_screen_line[usb_screen_line_len++] = c;
    }
}
/* usb_printk — printf + buffer + UDP via eth0 */
int usb_printk(const char *fmt, ...) {
    char line[2048];
    extern int netdebug_vsnprintf(char *buf, int size, const char *f, va_list args);
    va_list ap;
    va_start(ap, fmt);
    int len = netdebug_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    /* Always terminate before handing the buffer to console/VGA code. */
    line[sizeof(line) - 1] = '\0';
    if (usb_console_enabled)
        printf("%s", line);
    if (len <= 0) return len;
    if (len >= (int)sizeof(line))
        len = sizeof(line) - 1;
    if (usb_console_enabled)
        usb_log_write_screen_lines(line, len);
    /* Length was clamped before screen and ring-buffer output. */
    usb_log_write(line, len);
    if (usb_log_contains(line, len, "rtl8188eu")) {
        int i;
        for (i = 0; i < len; i++) {
            rtl8188_buf[rtl8188_w % USB_LOG_SZ] = line[i];
            rtl8188_w++;
        }
    }
    if (usb_log_contains(line, len, "aic8800dc")) {
        int i;
        for (i = 0; i < len; i++) {
            aic8800dc_buf[aic8800dc_w % USB_LOG_SZ] = line[i];
            aic8800dc_w++;
        }
    }

    return len;
}

/* usb_log_flush_udp — batch send after USB init */
void usb_log_flush_udp(void) {
    /* No implicit remote destination is permitted.  USB logs are sent only
     * by an explicit command that supplies a destination address. */
    printf("[usb_log] UDP flush skipped: no destination configured\n");
    return;
#if 0
    net_device_t *dev = net_device_get("eth0");
    if (!dev) { printf("[usb_log] no eth0\n"); return; }
    usb_log_snapshot();
    char *buf = (char*)usb_log_get_buf();
    int len = usb_log_get_size();
    if (len <= 0) return;
    for (int off = 0; off < len; off += 1400) {
        int chunk = (len - off > 1400) ? 1400 : (len - off);
        udp_output(dev, 0, 9999, 50000, (uint8_t*)(buf+off), chunk);
    }
    printf("[usb_log] flushed %d bytes UDP via %s\n", len, dev->name);
#endif
}
