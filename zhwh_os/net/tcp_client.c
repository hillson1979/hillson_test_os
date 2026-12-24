#include "net_tcp_client.h"
#include "net.h"
#include "string.h"
#include "kernel/task.h"
#include "kernel/errno.h"
#include "netdebug.h"

enum { TCP_CLIENT_CLOSED, TCP_CLIENT_SYN_SENT, TCP_CLIENT_ESTABLISHED,
       TCP_CLIENT_FIN_WAIT };

static struct net_tcp_client *active_client;

/* Timer IRQs are expected to advance ticks, but a synchronous syscall must
 * still have a hard escape hatch if that interrupt path is broken.  Count
 * consecutive progress iterations with no tick change; reset the counter as
 * soon as the clock advances so normal TCP timeouts keep their full duration. */
#define TCP_STALLED_PROGRESS_LIMIT 5000000u
/* Fallback only when PIT ticks stop.  Twenty million TSC cycles per kernel
 * tick gives a multi-second ACK window on typical 2-4 GHz hardware while
 * still providing a finite deadline if timer IRQ delivery is broken. */
#define TCP_FALLBACK_TSC_PER_TICK 20000000ull

struct tcp_deadline {
    uint32_t start;
    uint32_t last;
    uint32_t stalled_progress;
    uint64_t start_tsc;
};

static uint64_t tcp_read_tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static uint32_t tcp_ticks_now(void)
{
    /* ticks is written by an interrupt handler.  The legacy declaration is
     * not volatile, so force an actual load at every deadline check. */
    return *(volatile uint32_t *)&ticks;
}

static void tcp_deadline_start(struct tcp_deadline *deadline)
{
    deadline->start = tcp_ticks_now();
    deadline->last = deadline->start;
    deadline->stalled_progress = 0;
    deadline->start_tsc = tcp_read_tsc();
}

/* 0 = continue, 1 = tick timeout, 2 = timer/progress guard timeout. */
static int tcp_deadline_expired(struct tcp_deadline *deadline,
                                uint32_t timeout)
{
    uint32_t now = tcp_ticks_now();
    if ((uint32_t)(now - deadline->start) >= timeout)
        return 1;
    if (now != deadline->last) {
        deadline->last = now;
        deadline->stalled_progress = 0;
        return 0;
    }
    if ((uint64_t)(tcp_read_tsc() - deadline->start_tsc) >=
        (uint64_t)timeout * TCP_FALLBACK_TSC_PER_TICK)
        return 2;
    if (++deadline->stalled_progress >= TCP_STALLED_PROGRESS_LIMIT)
        return 2;
    return 0;
}

static void tcp_progress(net_device_t *dev)
{
    net_poll_rx(dev);
    arp_pending_poll();
    netdebug_poll();
}

static int tcp_wait(net_device_t *dev, volatile uint8_t *value,
                    uint8_t wanted, uint32_t timeout)
{
    struct tcp_deadline deadline;
    tcp_deadline_start(&deadline);
    while (*value != wanted) {
        int expired = tcp_deadline_expired(&deadline, timeout);
        if (expired) {
            if (expired == 2)
                netdebug_error("[printer] TCP state wait aborted: timer did not advance\n");
            return -1;
        }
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
    struct tcp_deadline deadline;
    int result;

    if (!dev) return -1;
    tcp_deadline_start(&deadline);
    for (;;) {
        result = tcp_emit(c, flags, data, length);
        if (result >= 0) return 0;
        if (result != -EAGAIN) return result;
        if (tcp_deadline_expired(&deadline, timeout)) {
            netdebug_error("[printer] TCP TX queue remained busy; aborting send\n");
            return result;
        }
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
    c->local_port = (uint16_t)(49152u + (tcp_ticks_now() & 8191u));
    c->send_sequence = tcp_ticks_now() ^ 0x48504d30u;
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
        struct tcp_deadline deadline;
        int emit_result = tcp_emit_wait(c, TCP_ACK | TCP_PSH, p, chunk,
                                        timeout);
        if (emit_result < 0) return emit_result;
        tcp_deadline_start(&deadline);
        while (c->acknowledged_sequence < expected) {
            int expired = tcp_deadline_expired(&deadline, timeout);
            if (c->reset || expired) {
                if (expired == 2)
                    netdebug_error("[printer] TCP ACK wait aborted: timer did not advance\n");
                return -3;
            }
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
    struct tcp_deadline deadline;
    uint32_t count;
    if (!c || c != active_client || !buffer || !capacity) return -1;
    tcp_deadline_start(&deadline);
    while (!c->receive_length && !c->reset &&
           c->state != TCP_CLIENT_CLOSED) {
        int expired = tcp_deadline_expired(&deadline, timeout);
        if (expired) {
            if (expired == 2)
                netdebug_error("[printer] TCP receive aborted: timer did not advance\n");
            return 0;
        }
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
