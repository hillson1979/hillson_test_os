/*
 * DeepSeek remote API adapter.
 *
 * This file describes the small UDP wire client used by HillsonOS.  The OS
 * sends HAI1 + request-id + UTF-8 prompt to the Windows bridge; the bridge
 * performs the HTTPS request to DeepSeek and returns HAI1 + request-id + the
 * UTF-8 answer.  The adapter deliberately contains no API key: credentials
 * stay on the Windows host.
 */
#include "libuser.h"
#include "deepseek_api.h"

#define DEEPSEEK_MAGIC_0 'H'
#define DEEPSEEK_MAGIC_1 'A'
#define DEEPSEEK_MAGIC_2 'I'
#define DEEPSEEK_MAGIC_3 '1'
#define DEEPSEEK_HEADER_SIZE 8
#define DEEPSEEK_TIMEOUT_SECONDS 60u
#define DEEPSEEK_SEND_RETRY_SECONDS 1u
#define DEEPSEEK_RETRY_SECONDS 5u
#define DEEPSEEK_RX_DRAIN_LIMIT 16

static uint32_t g_request_id;
static uint32_t g_request_start;
static int g_request_active;
static int g_socket_fd = -1;
static int g_last_stage;
static int g_last_transport_result;
static char g_request_packet[512];
static int g_request_packet_len;
static char g_bridge_ip[32];
static int g_bridge_port;
static uint32_t g_last_send;
static int g_send_attempted;

int deepseek_api_last_stage(void) { return g_last_stage; }
int deepseek_api_last_transport_result(void) { return g_last_transport_result; }
int deepseek_api_socket_fd(void) { return g_socket_fd; }

static void deepseek_close_socket(void)
{
    if (g_socket_fd >= 0)
        (void)net_socket_close(g_socket_fd);
    g_socket_fd = -1;
}

/* Keep one UDP endpoint for the lifetime of the desktop process.  Closing and
 * recreating the socket after every reply is unnecessary for UDP and used to
 * make the second request depend on a fresh close/create/bind cycle.  The
 * fixed source port also lets the Windows bridge and packet captures identify
 * one stable HillsonOS client. */
static int deepseek_ensure_socket(void)
{
    if (g_socket_fd >= 0)
        return 0;
    g_socket_fd = net_socket();
    if (g_socket_fd < 0)
        return -1;
    if (net_socket_bind(g_socket_fd, 45001) < 0) {
        deepseek_close_socket();
        return -1;
    }
    return 0;
}

int deepseek_api_begin(const char *bridge_ip, int bridge_port,
                       uint32_t request_id, const char *prompt)
{
    int prompt_len = 0;
    int i;

    g_last_stage = 0;
    g_last_transport_result = 0;
    if (!bridge_ip || !prompt)
        return -1;
    if (g_request_active &&
        (uint32_t)(time_seconds() - g_request_start) <
        DEEPSEEK_TIMEOUT_SECONDS)
        return -7;
    g_request_active = 0;
    while (prompt[prompt_len] &&
           prompt_len < (int)sizeof(g_request_packet) -
                        DEEPSEEK_HEADER_SIZE - 1)
        ++prompt_len;
    if (prompt[prompt_len])
        return -2;

    g_request_packet[0] = DEEPSEEK_MAGIC_0;
    g_request_packet[1] = DEEPSEEK_MAGIC_1;
    g_request_packet[2] = DEEPSEEK_MAGIC_2;
    g_request_packet[3] = DEEPSEEK_MAGIC_3;
    g_request_packet[4] = (char)(request_id >> 24);
    g_request_packet[5] = (char)(request_id >> 16);
    g_request_packet[6] = (char)(request_id >> 8);
    g_request_packet[7] = (char)request_id;
    memcpy(g_request_packet + DEEPSEEK_HEADER_SIZE, prompt, prompt_len);
    g_request_packet_len = DEEPSEEK_HEADER_SIZE + prompt_len;
    for (i = 0; bridge_ip[i] && i < (int)sizeof(g_bridge_ip) - 1; ++i)
        g_bridge_ip[i] = bridge_ip[i];
    g_bridge_ip[i] = 0;
    g_bridge_port = bridge_port;

    g_request_id = request_id;
    g_request_start = time_seconds();
    g_last_send = 0;
    g_send_attempted = 0;
    g_request_active = 1;
    /* The Enter-key handler only records the request.  Network selection,
     * socket setup, ARP and transmission are advanced by poll() after the
     * desktop has regained control. */
    g_last_stage = 1; /* queued; network device not selected yet */
    return 0;
}

/* Returns 0 while pending, a positive answer length on success, or a
 * negative error/timeout. This function never waits or polls USB itself. */
int deepseek_api_poll(char *answer, int answer_capacity)
{
    char reply[1400];
    struct net_sockaddr source;
    int received;
    int drain;
    uint32_t now;

    if (!answer || answer_capacity < 2)
        return -1;
    if (!g_request_active)
        return -6;

    /* Every call does bounded work and returns to the desktop.  This syscall
     * also advances asynchronous Wi-Fi TX and RX transfers. */
    (void)net_poll_rx_step();

    now = time_seconds();
    if ((uint32_t)(now - g_request_start) >= DEEPSEEK_TIMEOUT_SECONDS) {
        g_request_active = 0;
        answer[0] = 0;
        return -5;
    }

    if (g_last_stage == 1) {
        g_last_transport_result = net_set_device("wlan1");
        if (g_last_transport_result < 0)
            return 0;
        g_last_stage = 2;
    }
    if (g_last_stage == 2) {
        g_last_transport_result = deepseek_ensure_socket();
        if (g_last_transport_result < 0)
            return 0;
        g_last_stage = 3;
    }
    if (g_last_stage == 3 &&
        (!g_send_attempted ||
         (uint32_t)(now - g_last_send) >= DEEPSEEK_SEND_RETRY_SECONDS)) {
        g_last_transport_result = net_socket_sendto(
            g_socket_fd, g_bridge_ip, g_bridge_port, g_request_packet,
            g_request_packet_len);
        g_last_send = now;
        g_send_attempted = 1;
        if (g_last_transport_result >= 0)
            g_last_stage = 4;
    }
    if (g_last_stage != 4)
        return 0;

    for (drain = 0; drain < DEEPSEEK_RX_DRAIN_LIMIT; ++drain) {
        received = net_socket_recvfrom(g_socket_fd, reply, sizeof(reply),
                                       &source);
        if (received <= 0)
            break;
        if (received > DEEPSEEK_HEADER_SIZE &&
            reply[0] == DEEPSEEK_MAGIC_0 &&
            reply[1] == DEEPSEEK_MAGIC_1 &&
            reply[2] == DEEPSEEK_MAGIC_2 &&
            reply[3] == DEEPSEEK_MAGIC_3 &&
            (uint8_t)reply[4] == (uint8_t)(g_request_id >> 24) &&
            (uint8_t)reply[5] == (uint8_t)(g_request_id >> 16) &&
            (uint8_t)reply[6] == (uint8_t)(g_request_id >> 8) &&
            (uint8_t)reply[7] == (uint8_t)g_request_id) {
            int payload = received - DEEPSEEK_HEADER_SIZE;
            if (payload >= answer_capacity)
                payload = answer_capacity - 1;
            memcpy(answer, reply + DEEPSEEK_HEADER_SIZE, payload);
            answer[payload] = 0;
            g_request_active = 0;
            return payload;
        }
    }

    if ((uint32_t)(now - g_last_send) >= DEEPSEEK_RETRY_SECONDS) {
        /* UDP is intentionally connectionless.  Reuse the same socket and
         * request id so a lost Wi-Fi/USB transmission can recover without
         * creating duplicate model work on a caching bridge. */
        g_last_transport_result = net_socket_sendto(
            g_socket_fd, g_bridge_ip, g_bridge_port, g_request_packet,
            g_request_packet_len);
        g_last_send = now;
    }
    return 0;
}

/* Send one prompt to the Windows DeepSeek bridge.  The caller supplies the
 * bridge address and receives a NUL-terminated UTF-8 answer. */
int deepseek_api_request(const char *bridge_ip, int bridge_port,
                         uint32_t request_id, const char *prompt,
                         char *answer, int answer_capacity)
{
    int rc;
    if (!answer || answer_capacity < 2)
        return -1;
    rc = deepseek_api_begin(bridge_ip, bridge_port, request_id, prompt);
    if (rc < 0)
        return rc;
    for (;;) {
        rc = deepseek_api_poll(answer, answer_capacity);
        if (rc != 0)
            return rc;
        yield();
    }
}
