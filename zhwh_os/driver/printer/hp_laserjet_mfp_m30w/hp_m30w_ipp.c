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

static uint32_t build_ipp(uint8_t *out, const char *printer_uri,
                          const char *document_format,
                          const char *job_name)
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
    at = ipp_string(out, at, 0x49, "document-format", document_format);
    at = ipp_string(out, at, 0x42, "job-name", job_name);
    out[at++] = 3;                       /* end attributes */
    return at;
}

static uint8_t ascii_lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

static int range_contains_ci(const uint8_t *data, int start, int end,
                             const char *text)
{
    int i, j;
    for (i = start; i < end; ++i) {
        for (j = 0; text[j] && i + j < end; ++j)
            if (ascii_lower(data[i + j]) != ascii_lower((uint8_t)text[j]))
                break;
        if (!text[j]) return 1;
    }
    return 0;
}

static int hex_value(uint8_t c)
{
    c = ascii_lower(c);
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Returns 0 for an IPP success, 1 for an IPP error, -1 for an invalid HTTP
 * response, -2 when another TCP segment is required, and -3 for malformed
 * chunked framing. */
static int response_ipp_status(const uint8_t *data, int length,
                               uint8_t *major, uint8_t *minor,
                               uint16_t *status)
{
    int body = -1, i;

    if (length < 12) return -2;
    if (data[0] != 'H' || data[1] != 'T' || data[2] != 'T' ||
        data[3] != 'P' || data[9] != '2' || data[10] != '0' ||
        data[11] != '0') return -1;
    for (i = 0; i + 3 < length; ++i) {
        if (data[i] == '\r' && data[i + 1] == '\n' &&
            data[i + 2] == '\r' && data[i + 3] == '\n') {
            body = i + 4;
            break;
        }
    }
    if (body < 0) return -2;

    if (range_contains_ci(data, 0, body, "transfer-encoding: chunked")) {
        int chunk_size = 0, digits = 0, value;
        i = body;
        while (i < length && data[i] != '\r' && data[i] != ';') {
            value = hex_value(data[i++]);
            if (value < 0) return -3;
            chunk_size = chunk_size * 16 + value;
            digits++;
        }
        if (!digits) return -3;
        if (i >= length) return -2;
        if (data[i] == ';') {
            while (i < length && data[i] != '\r') ++i;
            if (i >= length) return -2;
        }
        if (i + 1 >= length) return -2;
        if (data[i] != '\r' || data[i + 1] != '\n') return -3;
        body = i + 2;
        if (chunk_size < 4) return -3;
    }

    if (body + 4 > length) return -2;
    *major = data[body];
    *minor = data[body + 1];
    *status = ((uint16_t)data[body + 2] << 8) | data[body + 3];
    return (*status < 0x0100u) ? 0 : 1;
}

static const char *ipp_status_name(uint16_t status)
{
    switch (status) {
    case 0x0000: return "successful-ok";
    case 0x0001: return "successful-ok-ignored-or-substituted-attributes";
    case 0x0400: return "client-error-bad-request";
    case 0x0401: return "client-error-forbidden";
    case 0x0404: return "client-error-not-found";
    case 0x040b: return "client-error-document-format-not-supported";
    case 0x040c: return "client-error-attributes-or-values-not-supported";
    case 0x0500: return "server-error-internal-error";
    case 0x0503: return "server-error-version-not-supported";
    default: return "unknown";
    }
}

static int hp_m30w_print_document_at(uint32_t ip, uint16_t port,
                                     const char *path,
                                     const uint8_t *document,
                                     uint32_t document_length,
                                     const char *document_format,
                                     const char *job_name)
{
    struct hp_m30w_ipp_workspace *work = &ipp_workspace;
    uint32_t lock = 1;
    uint32_t ipp_length, at = 0, body_length;
    int received, part, response_result, receive_error, result;
    uint8_t ipp_major = 0, ipp_minor = 0;
    uint16_t ipp_status = 0xffffu;

    printer_log_enable();
    __asm__ volatile("xchgl %0, %1"
                     : "+r"(lock), "+m"(ipp_workspace_busy) :: "memory");
    if (lock != 0) {
        netdebug_error("[printer] test rejected: IPP workspace busy\n");
        return -14;
    }
    if (!ip || !port || !path || path[0] != '/' || !document ||
        !document_length || !document_format || !job_name) {
        netdebug_error("[printer] test rejected: invalid endpoint\n");
        result = -1;
        goto out;
    }
    netdebug_info("[printer] job start ip=%u.%u.%u.%u port=%u path=%s format=%s bytes=%u\n",
                  (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255,
                  ip & 255, port, path, document_format, document_length);
    build_printer_uri(work->printer_uri, ip, port, path);
    ipp_length = build_ipp(work->ipp, work->printer_uri, document_format,
                           job_name);
    body_length = ipp_length + document_length;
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
    netdebug_info("[printer] TCP connected; sending HTTP=%u IPP=%u document=%u bytes\n",
                  at, ipp_length, document_length);
    part = net_tcp_send(&work->client, work->header, at,
                        3u * PIT_FREQUENCY);
    if (part < 0) {
        netdebug_error("[printer] HTTP header send failed rc=%d\n", part);
        net_tcp_close(&work->client, PIT_FREQUENCY);
        result = -11;
        goto out;
    }
    part = net_tcp_send(&work->client, work->ipp, ipp_length,
                        3u * PIT_FREQUENCY);
    if (part < 0) {
        netdebug_error("[printer] IPP attributes send failed rc=%d\n", part);
        net_tcp_close(&work->client, PIT_FREQUENCY);
        result = -11;
        goto out;
    }
    part = net_tcp_send(&work->client, document, document_length,
                        3u * PIT_FREQUENCY);
    if (part < 0) {
        netdebug_error("[printer] document payload send failed rc=%d\n", part);
        net_tcp_close(&work->client, PIT_FREQUENCY);
        result = -11;
        goto out;
    }
    received = 0;
    receive_error = 0;
    response_result = -2;
    while ((uint32_t)received < sizeof(work->response)) {
        part = net_tcp_receive(&work->client, work->response + received,
                               sizeof(work->response) - (uint32_t)received,
                               received ? 3u * PIT_FREQUENCY
                                        : 10u * PIT_FREQUENCY);
        if (part < 0) {
            receive_error = part;
            break;
        }
        if (part == 0) break;
        received += part;
        response_result = response_ipp_status(work->response, received,
                                              &ipp_major, &ipp_minor,
                                              &ipp_status);
        netdebug_info("[printer] HTTP/IPP receive part=%d total=%d parse=%d\n",
                      part, received, response_result);
        if (response_result != -2) {
            if (response_result == 0 || response_result == 1)
                netdebug_info("[printer] IPP parsed version=%u.%u status=0x%x name=%s\n",
                              ipp_major, ipp_minor, ipp_status,
                              ipp_status_name(ipp_status));
            break;
        }
    }
    net_tcp_close(&work->client, PIT_FREQUENCY);
    if (received <= 0 || receive_error < 0) {
        netdebug_error("[printer] no complete HTTP/IPP response bytes=%d rc=%d\n",
                       received, receive_error);
        result = -12;
        goto out;
    }
    netdebug_info("[printer] HTTP/IPP response bytes=%d HTTP=%c%c%c status=%c%c%c\n",
                  received, work->response[0], work->response[1], work->response[2],
                  received > 11 ? work->response[9] : '?',
                  received > 11 ? work->response[10] : '?',
                  received > 11 ? work->response[11] : '?');
    if (response_result == 0) {
        netdebug_info("[printer] print job accepted IPP=%u.%u status=0x%x\n",
                      ipp_major, ipp_minor, ipp_status);
        result = 0;
        goto out;
    }
    if (response_result == 1)
        netdebug_error("[printer] printer rejected job IPP=%u.%u status=0x%x name=%s\n",
                       ipp_major, ipp_minor, ipp_status,
                       ipp_status_name(ipp_status));
    else
        netdebug_error("[printer] malformed/incomplete IPP response parse=%d bytes=%d\n",
                       response_result, received);
    result = -13;
out:
    __asm__ volatile("movl $0, %0" : "=m"(ipp_workspace_busy) :: "memory");
    return result;
}

int hp_laserjet_mfp_m30w_print_test_page_at(uint32_t ip, uint16_t port,
                                            const char *path)
{
    return hp_m30w_print_document_at(
        ip, port, path, (const uint8_t *)test_pdf,
        (uint32_t)sizeof(test_pdf) - 1u, "application/pdf",
        "Hillson OS test page");
}

int hp_laserjet_mfp_m30w_print_text_at(uint32_t ip, uint16_t port,
                                       const char *path, const char *text,
                                       uint32_t length)
{
    return hp_m30w_print_document_at(
        ip, port, path, (const uint8_t *)text, length,
        "text/plain", "Hillson OS text file");
}

int hp_laserjet_mfp_m30w_print_test_page(void)
{
    return hp_laserjet_mfp_m30w_print_test_page_at(
        (192u << 24) | (168u << 16) | 107u, HP_M30W_IPP_PORT,
        HP_M30W_IPP_PATH);
}
