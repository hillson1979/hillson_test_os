#include "discovery.h"
#include "net.h"
#include "net_socket.h"
#include "string.h"
#include "kernel/task.h"
#include "printer_log.h"
#include "netdebug.h"

#define MDNS_ADDRESS 0xe00000fbu
#define MDNS_PORT 5353
#define DNS_TYPE_A 1
#define DNS_TYPE_PTR 12
#define DNS_TYPE_TXT 16
#define DNS_TYPE_SRV 33

static struct printer_discovered found[PRINTER_DISCOVERY_MAX];
static int found_count;

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static int text_equal(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

static int text_contains(const char *text, const char *part)
{
    while (*text) {
        const char *a = text, *b = part;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (!*b) return 1;
        ++text;
    }
    return 0;
}

static int dns_name(const uint8_t *packet, uint32_t length, uint32_t *offset,
                    char *output, uint32_t capacity)
{
    uint32_t pos = *offset, out = 0, resume = 0, jumps = 0;
    int jumped = 0;
    while (pos < length && jumps++ < 32) {
        uint8_t label = packet[pos++];
        if (!label) {
            if (!jumped) *offset = pos; else *offset = resume;
            if (capacity) output[out < capacity ? out : capacity - 1] = 0;
            return 0;
        }
        if ((label & 0xc0u) == 0xc0u) {
            uint32_t pointer;
            if (pos >= length) return -1;
            pointer = ((uint32_t)(label & 0x3fu) << 8) | packet[pos++];
            if (pointer >= length) return -1;
            if (!jumped) { resume = pos; jumped = 1; }
            pos = pointer;
            continue;
        }
        if (label > 63 || pos + label > length) return -1;
        if (out && out + 1 < capacity) output[out++] = '.';
        while (label--) {
            if (out + 1 < capacity) output[out++] = (char)packet[pos];
            ++pos;
        }
    }
    return -1;
}

static uint32_t dns_question(uint8_t *packet, uint32_t at, const char *name)
{
    const char *start = name, *p = name;
    while (1) {
        if (*p == '.' || *p == 0) {
            uint32_t n = (uint32_t)(p - start), i;
            packet[at++] = (uint8_t)n;
            for (i = 0; i < n; ++i) packet[at++] = (uint8_t)start[i];
            if (!*p) break;
            start = ++p;
        } else ++p;
    }
    packet[at++] = 0;
    packet[at++] = 0; packet[at++] = DNS_TYPE_PTR;
    packet[at++] = 0; packet[at++] = 1;
    return at;
}

static void copy_field(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
}

static int find_service(const char *instance)
{
    int i;
    for (i = 0; i < found_count; ++i)
        if (text_equal(found[i].name, instance)) return i;
    if (found_count >= PRINTER_DISCOVERY_MAX) return -1;
    memset(&found[found_count], 0, sizeof(found[found_count]));
    copy_field(found[found_count].name, sizeof(found[found_count].name), instance);
    copy_field(found[found_count].path, sizeof(found[found_count].path), "/ipp/print");
    return found_count++;
}

static void parse_txt(struct printer_discovered *item, const uint8_t *data,
                      uint32_t length)
{
    uint32_t at = 0;
    while (at < length) {
        uint32_t n = data[at++], start = at;
        char capability[192];
        if (at + n > length) return;
        if (n > 3 && data[at] == 'r' && data[at+1] == 'p' && data[at+2] == '=') {
            uint32_t out = 0; at += 3; n -= 3;
            if (out + 1 < sizeof(item->path)) item->path[out++] = '/';
            while (n-- && out + 1 < sizeof(item->path)) item->path[out++] = (char)data[at++];
            item->path[out] = 0;
        }
        /* Capture the two fields that decide which test-page encoder to use.
         * Do not store them in the userspace ABI yet; a compact UDP line is
         * enough to select PDF, PWG Raster or Apple Raster on the next pass. */
        if ((n > 4 && data[start] == 'p' && data[start + 1] == 'd' &&
             data[start + 2] == 'l' && data[start + 3] == '=') ||
            (n > 4 && data[start] == 'U' && data[start + 1] == 'R' &&
             data[start + 2] == 'F' && data[start + 3] == '=')) {
            uint32_t i, copy = n < sizeof(capability) - 1u ?
                               n : sizeof(capability) - 1u;
            for (i = 0; i < copy; ++i)
                capability[i] = (char)data[start + i];
            capability[copy] = 0;
            netdebug_info("[printer] mDNS TXT %s\n", capability);
        }
        at = start + data[start - 1];
    }
}

static void parse_response(const uint8_t *packet, uint32_t length)
{
    uint32_t at = 12, records, i;
    char owner[128], target[128];
    struct { char owner[128]; uint32_t address; } addresses[8];
    int address_count = 0;
    if (length < 12 || !(be16(packet + 2) & 0x8000u)) return;
    netdebug_debug("[printer] mDNS response bytes=%u answers=%u authority=%u additional=%u\n",
                   length, be16(packet + 6), be16(packet + 8), be16(packet + 10));
    for (i = 0; i < be16(packet + 4); ++i) {
        if (dns_name(packet, length, &at, owner, sizeof(owner)) < 0 || at + 4 > length) {
            netdebug_error("[printer] DNS question parse failed index=%u offset=%u length=%u\n",
                           i, at, length);
            return;
        }
        netdebug_debug("[printer] DNS question index=%u name=%s type=%u class=%u\n",
                       i, owner, be16(packet + at), be16(packet + at + 2));
        at += 4;
    }
    records = (uint32_t)be16(packet + 6) + be16(packet + 8) + be16(packet + 10);
    for (i = 0; i < records; ++i) {
        uint16_t type, rdlength; uint32_t rdata; int slot = -1;
        if (dns_name(packet, length, &at, owner, sizeof(owner)) < 0 || at + 10 > length) {
            netdebug_error("[printer] DNS record header parse failed index=%u offset=%u length=%u\n",
                           i, at, length);
            return;
        }
        type = be16(packet + at); rdlength = be16(packet + at + 8); at += 10;
        rdata = at;
        /* Log only records relevant to IPP discovery.  Keeping the stream
         * compact matters because UDP diagnostics are intentionally lossy. */
        if (type == DNS_TYPE_PTR || type == DNS_TYPE_SRV ||
            type == DNS_TYPE_TXT || type == DNS_TYPE_A)
            netdebug_debug("[printer] DNS record index=%u owner=%s type=%u rdlength=%u\n",
                           i, owner, type, rdlength);
        if (at + rdlength > length) {
            netdebug_error("[printer] DNS record truncated index=%u offset=%u rdlength=%u length=%u\n",
                           i, at, rdlength, length);
            return;
        }
        if (type == DNS_TYPE_PTR && (text_contains(owner, "_ipp._tcp.local") ||
                                     text_contains(owner, "_ipps._tcp.local"))) {
            uint32_t name_at = rdata;
            target[0] = 0;
            if (dns_name(packet, length, &name_at, target, sizeof(target)) == 0) {
                (void)find_service(target);
                netdebug_info("[printer] mDNS PTR instance=%s\n", target);
            } else {
                netdebug_error("[printer] mDNS PTR target parse failed offset=%u\n", rdata);
            }
        } else if (type == DNS_TYPE_SRV && rdlength >= 6) {
            slot = find_service(owner);
            if (slot >= 0) {
                uint32_t name_at = rdata + 6;
                found[slot].port = be16(packet + rdata + 4);
                if (dns_name(packet, length, &name_at, target, sizeof(target)) == 0)
                    copy_field(found[slot].host, sizeof(found[slot].host), target);
                found[slot].secure = text_contains(owner, "._ipps._tcp.local") ? 1 : 0;
                netdebug_info("[printer] mDNS SRV service=%s host=%s port=%u secure=%u\n",
                              owner, found[slot].host, found[slot].port,
                              found[slot].secure);
            }
        } else if (type == DNS_TYPE_TXT) {
            slot = find_service(owner);
            if (slot >= 0) parse_txt(&found[slot], packet + rdata, rdlength);
        } else if (type == DNS_TYPE_A && rdlength == 4 && address_count < 8) {
            copy_field(addresses[address_count].owner, sizeof(addresses[address_count].owner), owner);
            addresses[address_count++].address = be32(packet + rdata);
            netdebug_info("[printer] mDNS A host=%s ip=%u.%u.%u.%u\n", owner,
                          packet[rdata], packet[rdata + 1],
                          packet[rdata + 2], packet[rdata + 3]);
        }
        at += rdlength;
    }
    for (i = 0; i < (uint32_t)found_count; ++i) {
        int a;
        for (a = 0; a < address_count; ++a)
            if (text_equal(found[i].host, addresses[a].owner)) {
                found[i].address = addresses[a].address;
                netdebug_info("[printer] endpoint ready name=%s host=%s ip=%u.%u.%u.%u port=%u path=%s\n",
                              found[i].name, found[i].host,
                              (found[i].address >> 24) & 255,
                              (found[i].address >> 16) & 255,
                              (found[i].address >> 8) & 255,
                              found[i].address & 255, found[i].port,
                              found[i].path);
                break;
            }
    }
}

void printer_discovery_clear(void)
{
    memset(found, 0, sizeof(found)); found_count = 0;
}

static int discovery_has_complete_endpoint(void)
{
    int i;
    for (i = 0; i < found_count; ++i)
        if (found[i].address && found[i].port)
            return 1;
    return 0;
}

int printer_discovery_scan(uint32_t timeout_ticks)
{
    uint8_t query[128], response[NET_SOCKET_DGRAM_MAX];
    struct net_sockaddr source; net_device_t *dev = net_device_get_default();
    uint32_t at = 12, start; int socket_fd, result;
    printer_log_enable();
    if (!dev || !dev->ip_addr) {
        netdebug_error("[printer] scan aborted: no configured IPv4 interface\n");
        return -1;
    }
    netdebug_info("[printer] scan start dev=%s ip=%u.%u.%u.%u timeout_ticks=%u\n",
                  dev->name, (dev->ip_addr >> 24) & 255,
                  (dev->ip_addr >> 16) & 255, (dev->ip_addr >> 8) & 255,
                  dev->ip_addr & 255, timeout_ticks);
    printer_discovery_clear(); memset(query, 0, sizeof(query));
    query[5] = 1;
    at = dns_question(query, at, "_ipp._tcp.local");
    socket_fd = net_socket_create(0x50524e54u);
    if (socket_fd < 0 || net_socket_bind(0x50524e54u, socket_fd, MDNS_PORT) < 0) {
        netdebug_error("[printer] scan failed: cannot bind UDP 5353 fd=%d\n", socket_fd);
        return -2;
    }
    if (udp_output(dev, MDNS_ADDRESS, MDNS_PORT, MDNS_PORT, query, at) < 0) {
        netdebug_error("[printer] scan failed: mDNS query send error\n");
        net_socket_close(0x50524e54u, socket_fd); return -3;
    }
    netdebug_info("[printer] mDNS query sent to 224.0.0.251:5353 bytes=%u\n", at);
    start = ticks;
    while ((uint32_t)(ticks - start) < timeout_ticks) {
        net_poll_rx(dev); arp_pending_poll(); printer_log_poll();
        result = net_socket_recvfrom(0x50524e54u, socket_fd, response,
                                     sizeof(response), &source);
        if (result > 0) {
            netdebug_debug("[printer] UDP packet from=%u.%u.%u.%u:%u bytes=%d\n",
                           (source.addr >> 24) & 255, (source.addr >> 16) & 255,
                           (source.addr >> 8) & 255, source.addr & 255,
                           source.port, result);
            parse_response(response, (uint32_t)result);
            /* A complete PTR/SRV/A response is enough for list/status/test.
             * Return immediately instead of continuing a synchronous GUI
             * syscall until the original deadline. */
            if (discovery_has_complete_endpoint()) {
                netdebug_info("[printer] complete endpoint received; ending scan early\n");
                break;
            }
        }
    }
    netdebug_debug("[printer] scan loop exited elapsed_ticks=%u found=%d\n",
                   (uint32_t)(ticks - start), found_count);
    result = net_socket_close(0x50524e54u, socket_fd);
    netdebug_debug("[printer] mDNS socket close rc=%d\n", result);
    for (result = 0; result < found_count;) {
        if (!found[result].address || !found[result].port) {
            found[result] = found[--found_count];
        } else ++result;
    }
    netdebug_info("[printer] scan complete usable_printers=%d\n", found_count);
    for (result = 0; result < found_count; ++result)
        netdebug_info("[printer] found index=%d name=%s host=%s ip=%u.%u.%u.%u port=%u path=%s\n",
                      result, found[result].name, found[result].host,
                      (found[result].address >> 24) & 255,
                      (found[result].address >> 16) & 255,
                      (found[result].address >> 8) & 255,
                      found[result].address & 255, found[result].port,
                      found[result].path);
    return found_count;
}

int printer_discovery_count(void) { return found_count; }

int printer_discovery_get(int index, struct printer_discovered *result)
{
    if (!result || index < 0 || index >= found_count) return -1;
    *result = found[index]; return 0;
}
