#include "net_tcp_client.h"
#include "net.h"
#include "string.h"
#include "kmalloc.h"
#include "kernel/task.h"
#include "kernel/errno.h"
#include "netdebug.h"

/*
 * Small, polling TCP implementation used by synchronous kernel clients.
 *
 * The old implementation was split between net/core.c and tcp_client.c,
 * which made packet ownership and retransmission difficult to reason about.
 * This file now owns TCP framing, input dispatch, connection state, timeout
 * handling and retransmission.  net/core.c only dispatches IPv4 protocol 6
 * packets to tcp_input() and provides ip_output().
 *
 * This is deliberately a single-active-client implementation.  It is enough
 * for the current IPP printer transport, but it is not a general socket TCP
 * stack yet.
 */

enum {
    TCP_CLIENT_CLOSED,
    TCP_CLIENT_SYN_SENT,
    TCP_CLIENT_ESTABLISHED,
    TCP_CLIENT_FIN_WAIT
};

#define TCP_CONNECT_ATTEMPTS 3
#define TCP_DATA_ATTEMPTS 3
#define TCP_MAX_SEGMENT_DATA 1200u

/* PIT_FREQUENCY is 100 Hz.  When a synchronous syscall prevents PIT ticks
 * from advancing, use the TSC as a finite fallback.  20 million cycles per
 * tick is approximately 10 ms on a 2 GHz CPU. */
#define TCP_FALLBACK_TSC_PER_TICK 20000000ull

struct tcp_deadline {
    uint32_t start_tick;
    uint64_t start_tsc;
};

static struct net_tcp_client *active_client;
static uint32_t tcp_connect_nonce;

static uint64_t tcp_read_tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static uint32_t tcp_ticks_now(void)
{
    /* ticks is updated by an interrupt handler but its legacy declaration is
     * not volatile.  Force a real load on every timeout check. */
    return *(volatile uint32_t *)&ticks;
}

static void tcp_deadline_start(struct tcp_deadline *deadline)
{
    deadline->start_tick = tcp_ticks_now();
    deadline->start_tsc = tcp_read_tsc();
}

/* 0 = not expired, 1 = PIT deadline, 2 = TSC fallback deadline. */
static int tcp_deadline_expired(const struct tcp_deadline *deadline,
                                uint32_t timeout_ticks)
{
    if (!timeout_ticks)
        timeout_ticks = 1;
    if ((uint32_t)(tcp_ticks_now() - deadline->start_tick) >= timeout_ticks)
        return 1;
    if ((uint64_t)(tcp_read_tsc() - deadline->start_tsc) >=
        (uint64_t)timeout_ticks * TCP_FALLBACK_TSC_PER_TICK)
        return 2;
    return 0;
}

static int tcp_seq_after(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

static int tcp_seq_at_or_after(uint32_t a, uint32_t b)
{
    return a == b || tcp_seq_after(a, b);
}

static void tcp_progress(net_device_t *dev)
{
    net_poll_rx(dev);
    arp_pending_poll();
    netdebug_poll();
}

static uint16_t tcp_checksum(net_device_t *dev, uint32_t dst_ip,
                             const uint8_t *data, uint32_t length)
{
    struct {
        uint32_t src_ip;
        uint32_t dst_ip;
        uint8_t zero;
        uint8_t protocol;
        uint16_t tcp_length;
    } pseudo;
    uint32_t total_length = sizeof(pseudo) + length;
    uint8_t *buffer;
    uint16_t result;

    pseudo.src_ip = htonl(dev->ip_addr);
    pseudo.dst_ip = htonl(dst_ip);
    pseudo.zero = 0;
    pseudo.protocol = IPPROTO_TCP;
    pseudo.tcp_length = htons((uint16_t)length);

    buffer = (uint8_t *)kmalloc(total_length);
    if (!buffer)
        return 0;
    memcpy(buffer, &pseudo, sizeof(pseudo));
    memcpy(buffer + sizeof(pseudo), data, length);
    result = internet_checksum((uint16_t *)buffer, total_length);
    kfree(buffer);
    return result;
}

int tcp_output(net_device_t *dev, uint32_t dst_ip, uint16_t src_port,
               uint16_t dst_port, uint32_t sequence, uint32_t acknowledge,
               uint8_t flags, uint8_t *data, uint32_t length)
{
    const uint32_t header_length = sizeof(tcp_hdr_t);
    uint32_t total_length = header_length + length;
    uint8_t *packet;
    tcp_hdr_t *tcp;
    int result;

    if (!dev || !dst_ip || !src_port || !dst_port ||
        total_length > ETH_MTU - sizeof(ip_hdr_t))
        return -1;

    packet = (uint8_t *)kmalloc(total_length);
    if (!packet)
        return -1;
    memset(packet, 0, total_length);
    tcp = (tcp_hdr_t *)packet;
    tcp->tcp_sport = htons(src_port);
    tcp->tcp_dport = htons(dst_port);
    tcp->tcp_seq = htonl(sequence);
    tcp->tcp_ack = htonl(acknowledge);
    tcp->tcp_off = (uint8_t)((header_length / 4u) << 4);
    tcp->tcp_flags = flags;
    tcp->tcp_win = htons(NET_TCP_RX_CAPACITY);
    if (data && length)
        memcpy(packet + header_length, data, length);
    tcp->tcp_sum = tcp_checksum(dev, dst_ip, packet, total_length);

    result = ip_output(dev, dst_ip, IPPROTO_TCP, packet, total_length);
    kfree(packet);
    return result;
}

static int tcp_emit(struct net_tcp_client *client, uint8_t flags,
                    const void *data, uint32_t length)
{
    net_device_t *dev = net_device_get_default();
    if (!dev)
        return -1;
    return tcp_output(dev, client->remote_ip, client->local_port,
                      client->remote_port, client->send_sequence,
                      client->receive_sequence, flags, (uint8_t *)data,
                      length);
}

/* AIC8800DC submission is asynchronous and its small TX queue can be busy.
 * Treat -EAGAIN as back pressure and keep polling until this attempt expires. */
static int tcp_emit_wait(struct net_tcp_client *client, uint8_t flags,
                         const void *data, uint32_t length,
                         uint32_t timeout_ticks)
{
    net_device_t *dev = net_device_get_default();
    struct tcp_deadline deadline;
    int result;

    if (!dev)
        return -1;
    tcp_deadline_start(&deadline);
    for (;;) {
        result = tcp_emit(client, flags, data, length);
        if (result >= 0)
            return 0;
        if (result != -EAGAIN)
            return result;
        if (tcp_deadline_expired(&deadline, timeout_ticks))
            return result;
        tcp_progress(dev);
    }
}

static int tcp_wait_state(net_device_t *dev, volatile uint8_t *state,
                          uint8_t wanted, uint32_t timeout_ticks)
{
    struct tcp_deadline deadline;
    tcp_deadline_start(&deadline);
    while (*state != wanted) {
        if (tcp_deadline_expired(&deadline, timeout_ticks))
            return -1;
        tcp_progress(dev);
    }
    return 0;
}

int net_tcp_connect(struct net_tcp_client *client, uint32_t remote_ip,
                    uint16_t remote_port, uint32_t timeout_ticks)
{
    net_device_t *dev = net_device_get_default();
    uint32_t attempt_timeout;
    uint32_t seed;
    uint64_t tsc;
    int attempt;
    int result;

    if (!client || !dev || !remote_ip || !remote_port || active_client)
        return -1;

    memset(client, 0, sizeof(*client));
    tsc = tcp_read_tsc();
    seed = (uint32_t)tsc ^ (uint32_t)(tsc >> 32) ^ tcp_ticks_now() ^
           (++tcp_connect_nonce * 0x9e3779b9u);
    client->remote_ip = remote_ip;
    client->remote_port = remote_port;
    client->local_port = (uint16_t)(49152u + (seed & 8191u));
    client->send_sequence = seed ^ 0x48504d30u;
    client->state = TCP_CLIENT_SYN_SENT;
    active_client = client;

    /* timeout_ticks is the retransmission timeout for each SYN, not a total
     * budget to divide between attempts.  Wi-Fi completion and the remote
     * ACK regularly take more than one third of the caller's timeout. */
    attempt_timeout = timeout_ticks;
    if (!attempt_timeout)
        attempt_timeout = 1;

    for (attempt = 1; attempt <= TCP_CONNECT_ATTEMPTS; ++attempt) {
        netdebug_info("[printer] TCP SYN attempt=%d local_port=%u seq=%u arp_pending=%d\n",
                      attempt, client->local_port, client->send_sequence,
                      arp_pending_count());
        result = tcp_emit_wait(client, TCP_SYN, 0, 0, attempt_timeout);
        if (result < 0 && result != -EAGAIN) {
            netdebug_error("[printer] TCP SYN submission failed attempt=%d rc=%d\n",
                           attempt, result);
            break;
        }
        if (result >= 0 &&
            tcp_wait_state(dev, &client->state, TCP_CLIENT_ESTABLISHED,
                           attempt_timeout) == 0)
            return 0;
        if (client->reset)
            break;
        netdebug_warn("[printer] TCP SYN timeout attempt=%d/%d; retransmitting\n",
                      attempt, TCP_CONNECT_ATTEMPTS);
    }

    netdebug_error("[printer] TCP connect failed local_port=%u reset=%u arp_pending=%d\n",
                   client->local_port, client->reset, arp_pending_count());
    active_client = 0;
    client->state = TCP_CLIENT_CLOSED;
    return -2;
}

int net_tcp_send(struct net_tcp_client *client, const void *data,
                 uint32_t length, uint32_t timeout_ticks)
{
    const uint8_t *cursor = (const uint8_t *)data;
    net_device_t *dev = net_device_get_default();
    uint32_t attempt_timeout;

    if (!client || client != active_client ||
        client->state != TCP_CLIENT_ESTABLISHED || (!data && length) || !dev)
        return -1;

    /* Give every transmission the full caller-provided ACK window.  Splitting
     * it by the retry count caused valid delayed ACKs to arrive just after we
     * had needlessly retransmitted the segment. */
    attempt_timeout = timeout_ticks;
    if (!attempt_timeout)
        attempt_timeout = 1;

    while (length) {
        uint32_t chunk = length > TCP_MAX_SEGMENT_DATA
                             ? TCP_MAX_SEGMENT_DATA : length;
        uint32_t expected_ack = client->send_sequence + chunk;
        int delivered = 0;
        int attempt;

        for (attempt = 1; attempt <= TCP_DATA_ATTEMPTS; ++attempt) {
            struct tcp_deadline deadline;
            int emit_result;
            int expired = 0;

            if (tcp_seq_at_or_after(client->acknowledged_sequence,
                                    expected_ack)) {
                delivered = 1;
                break;
            }

            emit_result = tcp_emit_wait(client, TCP_ACK | TCP_PSH, cursor,
                                        chunk, attempt_timeout);
            if (emit_result < 0 && emit_result != -EAGAIN)
                return emit_result;

            if (emit_result >= 0) {
                tcp_deadline_start(&deadline);
                while (!tcp_seq_at_or_after(client->acknowledged_sequence,
                                            expected_ack) && !client->reset) {
                    expired = tcp_deadline_expired(&deadline,
                                                   attempt_timeout);
                    if (expired)
                        break;
                    tcp_progress(dev);
                }
                if (tcp_seq_at_or_after(client->acknowledged_sequence,
                                        expected_ack)) {
                    delivered = 1;
                    break;
                }
            }

            if (client->reset)
                return -3;
            netdebug_warn("[printer] TCP data ACK timeout seq=%u bytes=%u attempt=%d/%d clock=%s; retransmitting\n",
                          client->send_sequence, chunk, attempt,
                          TCP_DATA_ATTEMPTS,
                          expired == 1 ? "pit" : "tsc");
        }

        if (!delivered) {
            netdebug_error("[printer] TCP data send exhausted retries seq=%u bytes=%u ack=%u\n",
                           client->send_sequence, chunk,
                           client->acknowledged_sequence);
            return -3;
        }

        client->send_sequence = expected_ack;
        cursor += chunk;
        length -= chunk;
    }
    return 0;
}

int net_tcp_receive(struct net_tcp_client *client, void *buffer,
                    uint32_t capacity, uint32_t timeout_ticks)
{
    net_device_t *dev = net_device_get_default();
    struct tcp_deadline deadline;
    uint32_t count;
    uint32_t remaining;
    uint32_t i;

    if (!client || client != active_client || !buffer || !capacity || !dev)
        return -1;

    tcp_deadline_start(&deadline);
    while (!client->receive_length && !client->reset &&
           client->state != TCP_CLIENT_CLOSED) {
        if (tcp_deadline_expired(&deadline, timeout_ticks))
            return 0;
        tcp_progress(dev);
    }
    if (client->reset)
        return -2;
    if (!client->receive_length)
        return 0;

    count = client->receive_length < capacity
                ? client->receive_length : capacity;
    memcpy(buffer, client->receive_buffer, count);
    remaining = client->receive_length - count;
    for (i = 0; i < remaining; ++i)
        client->receive_buffer[i] = client->receive_buffer[count + i];
    client->receive_length = remaining;
    return (int)count;
}

int net_tcp_close(struct net_tcp_client *client, uint32_t timeout_ticks)
{
    net_device_t *dev = net_device_get_default();

    if (!client || client != active_client || !dev)
        return -1;
    if (client->state != TCP_CLIENT_CLOSED && !client->reset) {
        client->state = TCP_CLIENT_FIN_WAIT;
        (void)tcp_emit(client, TCP_FIN | TCP_ACK, 0, 0);
        (void)tcp_wait_state(dev, &client->state, TCP_CLIENT_CLOSED,
                             timeout_ticks);
    }
    active_client = 0;
    client->state = TCP_CLIENT_CLOSED;
    return 0;
}

int net_tcp_client_input(void *device, uint32_t source_ip,
                         uint8_t *data, uint32_t length)
{
    net_device_t *dev = (net_device_t *)device;
    struct net_tcp_client *client = active_client;
    tcp_hdr_t *tcp = (tcp_hdr_t *)data;
    uint32_t header_length;
    uint32_t payload_length;
    uint32_t sequence;
    uint32_t acknowledge;
    int send_ack = 0;

    if (!client || !dev || source_ip != client->remote_ip ||
        length < sizeof(*tcp) || ntohs(tcp->tcp_sport) != client->remote_port ||
        ntohs(tcp->tcp_dport) != client->local_port)
        return 0;

    header_length = (uint32_t)(tcp->tcp_off >> 4) * 4u;
    if (header_length < sizeof(*tcp) || header_length > length)
        return 1;
    sequence = ntohl(tcp->tcp_seq);
    acknowledge = ntohl(tcp->tcp_ack);
    payload_length = length - header_length;

    /* Pure ACKs are high-volume and contend with the print stream for the
     * same Wi-Fi TX queue when mirrored over UDP.  Keep state-changing and
     * payload-bearing packets visible. */
    if (tcp->tcp_flags != TCP_ACK || payload_length)
        netdebug_debug("[printer] TCP RX flags=0x%x seq=%u ack=%u state=%u payload=%u\n",
                       tcp->tcp_flags, sequence, acknowledge, client->state,
                       payload_length);

    if (tcp->tcp_flags & TCP_RST) {
        client->reset = 1;
        client->state = TCP_CLIENT_CLOSED;
        netdebug_error("[printer] TCP peer reset connection\n");
        return 1;
    }

    if (client->state == TCP_CLIENT_SYN_SENT) {
        if ((tcp->tcp_flags & (TCP_SYN | TCP_ACK)) ==
                (TCP_SYN | TCP_ACK) &&
            acknowledge == client->send_sequence + 1u) {
            client->send_sequence = acknowledge;
            client->acknowledged_sequence = acknowledge;
            client->receive_sequence = sequence + 1u;
            client->state = TCP_CLIENT_ESTABLISHED;
            (void)tcp_emit(client, TCP_ACK, 0, 0);
        }
        return 1;
    }

    /* Never let a delayed duplicate ACK move the acknowledged edge back. */
    if ((tcp->tcp_flags & TCP_ACK) &&
        tcp_seq_after(acknowledge, client->acknowledged_sequence))
        client->acknowledged_sequence = acknowledge;

    /* A delayed duplicate SYN-ACK can follow a retransmitted SYN. */
    if ((tcp->tcp_flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK)) {
        (void)tcp_emit(client, TCP_ACK, 0, 0);
        return 1;
    }

    if (payload_length) {
        if (sequence == client->receive_sequence) {
            uint32_t room = NET_TCP_RX_CAPACITY - client->receive_length;
            uint32_t copy = payload_length < room ? payload_length : room;
            if (copy) {
                memcpy(client->receive_buffer + client->receive_length,
                       data + header_length, copy);
                client->receive_length += copy;
                client->receive_sequence += copy;
            }
        }
        /* ACK accepted data, duplicate data, and out-of-order data with the
         * current receive edge so the peer can recover. */
        send_ack = 1;
    }

    if (tcp->tcp_flags & TCP_FIN) {
        uint32_t fin_sequence = sequence + payload_length;
        if (fin_sequence == client->receive_sequence)
            client->receive_sequence++;
        client->state = TCP_CLIENT_CLOSED;
        send_ack = 1;
    }

    if (send_ack)
        (void)tcp_emit(client, TCP_ACK, 0, 0);
    return 1;
}

int tcp_input(net_device_t *dev, uint32_t source_ip,
              uint8_t *data, uint32_t length)
{
    if (!dev || !data || length < sizeof(tcp_hdr_t))
        return -1;
    if (net_tcp_client_input(dev, source_ip, data, length) > 0)
        return 0;
    /* No listening TCP sockets exist yet.  Silently ignore unmatched TCP
     * traffic instead of dumping payload bytes to the console. */
    return 0;
}
