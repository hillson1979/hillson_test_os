#include "net_tcp_client.h"
#include "net.h"
#include "string.h"
#include "kernel/task.h"
#include "kernel/errno.h"
#include "netdebug.h"

enum { TCP_CLIENT_CLOSED, TCP_CLIENT_SYN_SENT, TCP_CLIENT_ESTABLISHED,
       TCP_CLIENT_FIN_WAIT };

static struct net_tcp_client *active_client;

static void tcp_progress(net_device_t *dev)
{
    net_poll_rx(dev);
    arp_pending_poll();
    netdebug_poll();
}

static int tcp_wait(net_device_t *dev, volatile uint8_t *value,
                    uint8_t wanted, uint32_t timeout)
{
    uint32_t start = ticks;
    while (*value != wanted) {
        if ((uint32_t)(ticks - start) >= timeout)
            return -1;
        tcp_progress(dev);
    }
    return 0;
}

static int tcp_emit(struct net_tcp_client *c, uint8_t flags,
                    const void *data, uint32_t length)
{
    net_device_t *dev = net_device_get_default();
    if (!dev) return -1;
    return tcp_output(dev, c->remote_ip, c->local_port, c->remote_port,
                      c->send_sequence, c->receive_sequence, flags,
                      (uint8_t *)data, length);
}

/* AIC8800DC submission is asynchronous and its small TX queue can be busy
 * for a few progress iterations.  Treat -EAGAIN as back-pressure instead of
 * turning it into an immediate IPP failure. */
static int tcp_emit_wait(struct net_tcp_client *c, uint8_t flags,
                         const void *data, uint32_t length,
                         uint32_t timeout)
{
    net_device_t *dev = net_device_get_default();
    uint32_t start = ticks;
    int result;

    if (!dev) return -1;
    for (;;) {
        result = tcp_emit(c, flags, data, length);
        if (result >= 0) return 0;
        if (result != -EAGAIN) return result;
        if ((uint32_t)(ticks - start) >= timeout) return result;
        tcp_progress(dev);
    }
}

int net_tcp_connect(struct net_tcp_client *c, uint32_t ip, uint16_t port,
                    uint32_t timeout)
{
    net_device_t *dev = net_device_get_default();
    if (!c || !dev || !ip || !port || active_client) return -1;
    memset(c, 0, sizeof(*c));
    c->remote_ip = ip; c->remote_port = port;
    c->local_port = (uint16_t)(49152u + (ticks & 8191u));
    c->send_sequence = ticks ^ 0x48504d30u;
    c->state = TCP_CLIENT_SYN_SENT;
    active_client = c;
    if (tcp_emit_wait(c, TCP_SYN, 0, 0, timeout) < 0 ||
        tcp_wait(dev, &c->state, TCP_CLIENT_ESTABLISHED, timeout) < 0) {
        active_client = 0; c->state = TCP_CLIENT_CLOSED; return -2;
    }
    return 0;
}

int net_tcp_send(struct net_tcp_client *c, const void *data, uint32_t length,
                 uint32_t timeout)
{
    const uint8_t *p = (const uint8_t *)data;
    net_device_t *dev = net_device_get_default();
    if (!c || c != active_client || c->state != TCP_CLIENT_ESTABLISHED ||
        (!data && length)) return -1;
    while (length) {
        uint32_t chunk = length > 1200u ? 1200u : length;
        uint32_t expected = c->send_sequence + chunk;
        uint32_t start = ticks;
        int emit_result = tcp_emit_wait(c, TCP_ACK | TCP_PSH, p, chunk,
                                        timeout);
        if (emit_result < 0) return emit_result;
        while (c->acknowledged_sequence < expected) {
            if (c->reset || (uint32_t)(ticks - start) >= timeout) return -3;
            tcp_progress(dev);
        }
        c->send_sequence = expected; p += chunk; length -= chunk;
    }
    return 0;
}

int net_tcp_receive(struct net_tcp_client *c, void *buffer, uint32_t capacity,
                    uint32_t timeout)
{
    net_device_t *dev = net_device_get_default();
    uint32_t start = ticks, count;
    if (!c || c != active_client || !buffer || !capacity) return -1;
    while (!c->receive_length && !c->reset &&
           c->state != TCP_CLIENT_CLOSED) {
        if ((uint32_t)(ticks - start) >= timeout) return 0;
        tcp_progress(dev);
    }
    if (c->reset) return -2;
    if (!c->receive_length) return 0;
    count = c->receive_length < capacity ? c->receive_length : capacity;
    memcpy(buffer, c->receive_buffer, count);
    c->receive_length = 0;
    return (int)count;
}

int net_tcp_close(struct net_tcp_client *c, uint32_t timeout)
{
    net_device_t *dev = net_device_get_default();
    if (!c || c != active_client) return -1;
    /* A response may carry payload and FIN in the same segment.  The input
     * path has already acknowledged that FIN and marked the client CLOSED;
     * do not resurrect it as FIN_WAIT and wait for a second remote FIN. */
    if (c->state == TCP_CLIENT_CLOSED || c->reset) {
        active_client = 0;
        c->state = TCP_CLIENT_CLOSED;
        return 0;
    }
    c->state = TCP_CLIENT_FIN_WAIT;
    (void)tcp_emit(c, TCP_FIN | TCP_ACK, 0, 0);
    (void)tcp_wait(dev, &c->state, TCP_CLIENT_CLOSED, timeout);
    active_client = 0; c->state = TCP_CLIENT_CLOSED;
    return 0;
}

int net_tcp_client_input(void *device, uint32_t source_ip,
                         uint8_t *data, uint32_t length)
{
    net_device_t *dev = (net_device_t *)device;
    tcp_hdr_t *tcp = (tcp_hdr_t *)data;
    struct net_tcp_client *c = active_client;
    uint32_t header, payload_length, sequence, ack;
    if (!c || !dev || source_ip != c->remote_ip ||
        length < sizeof(*tcp) || ntohs(tcp->tcp_sport) != c->remote_port ||
        ntohs(tcp->tcp_dport) != c->local_port) return 0;
    header = (uint32_t)(tcp->tcp_off >> 4) * 4u;
    if (header < sizeof(*tcp) || header > length) return 1;
    sequence = ntohl(tcp->tcp_seq); ack = ntohl(tcp->tcp_ack);
    payload_length = length - header;
    if (tcp->tcp_flags & TCP_RST) { c->reset = 1; return 1; }
    if (tcp->tcp_flags & TCP_ACK) c->acknowledged_sequence = ack;
    if (c->state == TCP_CLIENT_SYN_SENT &&
        (tcp->tcp_flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) &&
        ack == c->send_sequence + 1u) {
        c->send_sequence = ack; c->receive_sequence = sequence + 1u;
        c->state = TCP_CLIENT_ESTABLISHED;
        (void)tcp_emit(c, TCP_ACK, 0, 0);
        return 1;
    }
    if (payload_length && sequence == c->receive_sequence) {
        uint32_t room = NET_TCP_RX_CAPACITY - c->receive_length;
        uint32_t copy = payload_length < room ? payload_length : room;
        memcpy(c->receive_buffer + c->receive_length, data + header, copy);
        c->receive_length += copy; c->receive_sequence += payload_length;
        (void)tcp_emit(c, TCP_ACK, 0, 0);
    }
    if (tcp->tcp_flags & TCP_FIN) {
        c->receive_sequence++;
        (void)tcp_emit(c, TCP_ACK, 0, 0);
        c->state = TCP_CLIENT_CLOSED;
    }
    return 1;
}
