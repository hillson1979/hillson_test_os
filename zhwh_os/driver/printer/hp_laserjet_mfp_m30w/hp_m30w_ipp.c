#include "hp_laserjet_mfp_m30w.h"
#include "net_tcp_client.h"
#include "net.h"
#include "string.h"
#include "kernel/task.h"
#include "../printer_log.h"
#include "netdebug.h"

#define HP_M30W_IPP_PORT 631
#define HP_M30W_IPP_PATH "/ipp/print"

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

static uint32_t build_ipp(uint8_t *out)
{
    uint32_t at = 0;
    out[at++] = 2; out[at++] = 0;       /* IPP 2.0 */
    out[at++] = 0; out[at++] = 2;       /* Print-Job */
    out[at++] = 0; out[at++] = 0; out[at++] = 0; out[at++] = 1;
    out[at++] = 1;                       /* operation attributes */
    at = ipp_string(out, at, 0x47, "attributes-charset", "utf-8");
    at = ipp_string(out, at, 0x48, "attributes-natural-language", "en");
    at = ipp_string(out, at, 0x45, "printer-uri",
                    "ipp://192.168.0.107:631/ipp/print");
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
    struct net_tcp_client client;
    uint8_t ipp[512], header[320], response[NET_TCP_RX_CAPACITY];
    uint32_t ipp_length = build_ipp(ipp), at = 0;
    uint32_t body_length = ipp_length + (uint32_t)sizeof(test_pdf) - 1u;
    int received;

    printer_log_enable();
    if (!ip || !port || !path || path[0] != '/') {
        netdebug_error("[printer] test rejected: invalid endpoint\n");
        return -1;
    }
    netdebug_info("[printer] test start ip=%u.%u.%u.%u port=%u path=%s pdf_bytes=%u\n",
                  (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255,
                  ip & 255, port, path, (uint32_t)sizeof(test_pdf) - 1u);
    at = append_text(header, at, "POST ");
    at = append_text(header, at, path);
    at = append_text(header, at, " HTTP/1.1\r\nHost: printer.local\r\nContent-Type: application/ipp\r\nContent-Length: ");
    at = append_decimal(header, at, body_length);
    at = append_text(header, at, "\r\nConnection: close\r\n\r\n");

    if (net_tcp_connect(&client, ip, port, 5u * PIT_FREQUENCY) < 0) {
        netdebug_error("[printer] TCP connect failed\n");
        return -10;
    }
    netdebug_info("[printer] TCP connected; sending HTTP=%u IPP=%u PDF=%u bytes\n",
                  at, ipp_length, (uint32_t)sizeof(test_pdf) - 1u);
    if (net_tcp_send(&client, header, at, 3u * PIT_FREQUENCY) < 0 ||
        net_tcp_send(&client, ipp, ipp_length, 3u * PIT_FREQUENCY) < 0 ||
        net_tcp_send(&client, test_pdf, sizeof(test_pdf) - 1u, 3u * PIT_FREQUENCY) < 0) {
        netdebug_error("[printer] TCP/IPP payload send failed\n");
        net_tcp_close(&client, PIT_FREQUENCY); return -11;
    }
    received = net_tcp_receive(&client, response, sizeof(response), 10u * PIT_FREQUENCY);
    net_tcp_close(&client, PIT_FREQUENCY);
    if (received <= 0) {
        netdebug_error("[printer] no HTTP/IPP response rc=%d\n", received);
        return -12;
    }
    netdebug_info("[printer] HTTP/IPP response bytes=%d HTTP=%c%c%c status=%c%c%c\n",
                  received, response[0], response[1], response[2],
                  received > 11 ? response[9] : '?',
                  received > 11 ? response[10] : '?',
                  received > 11 ? response[11] : '?');
    if (response_ok(response, received) == 0) {
        netdebug_info("[printer] test page accepted by printer\n");
        return 0;
    }
    netdebug_error("[printer] printer rejected or returned malformed IPP response\n");
    return -13;
}

int hp_laserjet_mfp_m30w_print_test_page(void)
{
    return hp_laserjet_mfp_m30w_print_test_page_at(
        (192u << 24) | (168u << 16) | 107u, HP_M30W_IPP_PORT,
        HP_M30W_IPP_PATH);
}
