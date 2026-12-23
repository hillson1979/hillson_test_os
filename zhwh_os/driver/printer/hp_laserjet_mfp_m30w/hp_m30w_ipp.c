#include "hp_laserjet_mfp_m30w.h"
#include "net_tcp_client.h"
#include "net.h"
#include "string.h"
#include "kernel/task.h"
#include "../printer_log.h"
#include "netdebug.h"

#define HP_M30W_IPP_PORT 631
#define HP_M30W_IPP_PATH "/ipp/print"

/* A kernel task has a 16 KiB stack.  Keeping the TCP client (which embeds a
 * 4 KiB receive queue) and another 4 KiB HTTP response on that stack can
 * overflow before the first statement in the function executes.  Printing
 * is serialized by the TCP client, so one static workspace is sufficient. */
struct hp_m30w_ipp_workspace {
    struct net_tcp_client client;
    uint8_t ipp[512];
    uint8_t header[320];
    uint8_t response[NET_TCP_RX_CAPACITY];
    char printer_uri[160];
};

static struct hp_m30w_ipp_workspace ipp_workspace;
static volatile uint32_t ipp_workspace_busy;

/* A small, self-contained one-page PDF.  The printer's IPP response remains
 * authoritative: unsupported PDF is reported as an IPP failure, not success. */
static const char test_pdf[] =
    "%PDF-1.4\n"
    "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
    "2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
    "3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 595 842]/Resources<</Font<</F1 4 0 R>>>>/Contents 5 0 R>>endobj\n"
    "4 0 obj<</Type/Font/Subtype/Type1/BaseFont/Helvetica-Bold>>endobj\n"
    "5 0 obj<</Length 105>>stream\n"
    "BT /F1 24 Tf 72 720 Td (Hillson OS Printer Test) Tj 0 -40 Td /F1 12 Tf (HP LaserJet MFP M30w) Tj ET\n"
    "endstream endobj\n"
    "xref\n0 6\n0000000000 65535 f \n0000000009 00000 n \n0000000058 00000 n \n0000000115 00000 n \n0000000234 00000 n \n0000000305 00000 n \n"
    "trailer<</Size 6/Root 1 0 R>>\nstartxref\n460\n%%EOF\n";

static uint32_t append_text(uint8_t *out, uint32_t at, const char *text)
{
    while (*text) out[at++] = (uint8_t)*text++;
    return at;
}

static uint32_t append_decimal(uint8_t *out, uint32_t at, uint32_t value)
{
    char reverse[12]; uint32_t count = 0;
    do { reverse[count++] = (char)('0' + value % 10u); value /= 10u; } while (value);
    while (count) out[at++] = (uint8_t)reverse[--count];
    return at;
}

static uint32_t ipp_string(uint8_t *out, uint32_t at, uint8_t tag,
                           const char *name, const char *value)
{
    uint16_t nl = (uint16_t)strlen(name), vl = (uint16_t)strlen(value);
    out[at++] = tag; out[at++] = (uint8_t)(nl >> 8); out[at++] = (uint8_t)nl;
    memcpy(out + at, name, nl); at += nl;
    out[at++] = (uint8_t)(vl >> 8); out[at++] = (uint8_t)vl;
    memcpy(out + at, value, vl); return at + vl;
}

static uint32_t append_ip_decimal(char *out, uint32_t at, uint32_t value)
{
    char reverse[4]; uint32_t count = 0;
    do { reverse[count++] = (char)('0' + value % 10u); value /= 10u; } while (value);
    while (count) out[at++] = reverse[--count];
    return at;
}

static void build_printer_uri(char *uri, uint32_t ip, uint16_t port,
                              const char *path)
{
    uint32_t at = 0; int shift;
    const char *prefix = "ipp://";
    while (*prefix) uri[at++] = *prefix++;
    for (shift = 24; shift >= 0; shift -= 8) {
        at = append_ip_decimal(uri, at, (ip >> shift) & 255u);
        if (shift) uri[at++] = '.';
    }
    uri[at++] = ':';
    at = append_ip_decimal(uri, at, port);
    while (*path && at + 1u < 160u) uri[at++] = *path++;
    uri[at] = 0;
}

static uint32_t build_ipp(uint8_t *out, const char *printer_uri)
{
    uint32_t at = 0;
    out[at++] = 2; out[at++] = 0;       /* IPP 2.0 */
    out[at++] = 0; out[at++] = 2;       /* Print-Job */
    out[at++] = 0; out[at++] = 0; out[at++] = 0; out[at++] = 1;
    out[at++] = 1;                       /* operation attributes */
    at = ipp_string(out, at, 0x47, "attributes-charset", "utf-8");
    at = ipp_string(out, at, 0x48, "attributes-natural-language", "en");
    at = ipp_string(out, at, 0x45, "printer-uri", printer_uri);
    at = ipp_string(out, at, 0x42, "requesting-user-name", "hillson");
    at = ipp_string(out, at, 0x49, "document-format", "application/pdf");
    at = ipp_string(out, at, 0x42, "job-name", "Hillson OS test page");
    out[at++] = 3;                       /* end attributes */
    return at;
}

static int response_ok(const uint8_t *data, int length)
{
    int body = -1, i;
    if (length < 12 || data[0] != 'H' || data[9] != '2' || data[10] != '0' || data[11] != '0')
        return -1;
    for (i = 0; i + 3 < length; ++i)
        if (data[i] == '\r' && data[i+1] == '\n' && data[i+2] == '\r' && data[i+3] == '\n') {
            body = i + 4; break;
        }
    if (body < 0 || body + 4 > length) return -2;
    /* IPP successful-ok and successful-ok-ignored-or-substituted-attributes. */
    if (data[body + 2] != 0 || data[body + 3] > 1) return -3;
    return 0;
}

int hp_laserjet_mfp_m30w_print_test_page_at(uint32_t ip, uint16_t port,
                                            const char *path)
{
    struct hp_m30w_ipp_workspace *work = &ipp_workspace;
    uint32_t lock = 1;
    uint32_t ipp_length, at = 0, body_length;
    int received, result;

    printer_log_enable();
    __asm__ volatile("xchgl %0, %1"
                     : "+r"(lock), "+m"(ipp_workspace_busy) :: "memory");
    if (lock != 0) {
        netdebug_error("[printer] test rejected: IPP workspace busy\n");
        return -14;
    }
    if (!ip || !port || !path || path[0] != '/') {
        netdebug_error("[printer] test rejected: invalid endpoint\n");
        result = -1;
        goto out;
    }
    netdebug_info("[printer] test start ip=%u.%u.%u.%u port=%u path=%s pdf_bytes=%u\n",
                  (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255,
                  ip & 255, port, path, (uint32_t)sizeof(test_pdf) - 1u);
    build_printer_uri(work->printer_uri, ip, port, path);
    ipp_length = build_ipp(work->ipp, work->printer_uri);
    body_length = ipp_length + (uint32_t)sizeof(test_pdf) - 1u;
    netdebug_info("[printer] IPP printer-uri=%s\n", work->printer_uri);
    at = append_text(work->header, at, "POST ");
    at = append_text(work->header, at, path);
    at = append_text(work->header, at, " HTTP/1.1\r\nHost: printer.local\r\nContent-Type: application/ipp\r\nContent-Length: ");
    at = append_decimal(work->header, at, body_length);
    at = append_text(work->header, at, "\r\nConnection: close\r\n\r\n");

    netdebug_info("[printer] TCP connect begin timeout_ticks=%u\n",
                  5u * PIT_FREQUENCY);
    if (net_tcp_connect(&work->client, ip, port, 5u * PIT_FREQUENCY) < 0) {
        netdebug_error("[printer] TCP connect failed\n");
        result = -10;
        goto out;
    }
    netdebug_info("[printer] TCP connected; sending HTTP=%u IPP=%u PDF=%u bytes\n",
                  at, ipp_length, (uint32_t)sizeof(test_pdf) - 1u);
    if (net_tcp_send(&work->client, work->header, at, 3u * PIT_FREQUENCY) < 0 ||
        net_tcp_send(&work->client, work->ipp, ipp_length, 3u * PIT_FREQUENCY) < 0 ||
        net_tcp_send(&work->client, test_pdf, sizeof(test_pdf) - 1u, 3u * PIT_FREQUENCY) < 0) {
        netdebug_error("[printer] TCP/IPP payload send failed\n");
        net_tcp_close(&work->client, PIT_FREQUENCY);
        result = -11;
        goto out;
    }
    received = net_tcp_receive(&work->client, work->response,
                               sizeof(work->response), 10u * PIT_FREQUENCY);
    net_tcp_close(&work->client, PIT_FREQUENCY);
    if (received <= 0) {
        netdebug_error("[printer] no HTTP/IPP response rc=%d\n", received);
        result = -12;
        goto out;
    }
    netdebug_info("[printer] HTTP/IPP response bytes=%d HTTP=%c%c%c status=%c%c%c\n",
                  received, work->response[0], work->response[1], work->response[2],
                  received > 11 ? work->response[9] : '?',
                  received > 11 ? work->response[10] : '?',
                  received > 11 ? work->response[11] : '?');
    if (response_ok(work->response, received) == 0) {
        netdebug_info("[printer] test page accepted by printer\n");
        result = 0;
        goto out;
    }
    netdebug_error("[printer] printer rejected or returned malformed IPP response\n");
    result = -13;
out:
    __asm__ volatile("movl $0, %0" : "=m"(ipp_workspace_busy) :: "memory");
    return result;
}

int hp_laserjet_mfp_m30w_print_test_page(void)
{
    return hp_laserjet_mfp_m30w_print_test_page_at(
        (192u << 24) | (168u << 16) | 107u, HP_M30W_IPP_PORT,
        HP_M30W_IPP_PATH);
}
