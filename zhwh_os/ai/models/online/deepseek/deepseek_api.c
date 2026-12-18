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

static uint32_t g_request_id;
static uint32_t g_request_start;
static int g_request_active;
static int g_socket_fd = -1;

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
    char packet[512];
    int prompt_len = 0;

    if (!bridge_ip || !prompt)
        return -1;
    if (g_request_active &&
        (uint32_t)(time_seconds() - g_request_start) <
        DEEPSEEK_TIMEOUT_SECONDS)
        return -7;
    g_request_active = 0;
    while (prompt[prompt_len] &&
           prompt_len < (int)sizeof(packet) - DEEPSEEK_HEADER_SIZE - 1)
        ++prompt_len;
    if (prompt[prompt_len])
        return -2;

    packet[0] = DEEPSEEK_MAGIC_0; packet[1] = DEEPSEEK_MAGIC_1;
    packet[2] = DEEPSEEK_MAGIC_2; packet[3] = DEEPSEEK_MAGIC_3;
    packet[4] = (char)(request_id >> 24); packet[5] = (char)(request_id >> 16);
    packet[6] = (char)(request_id >> 8);  packet[7] = (char)request_id;
    memcpy(packet + DEEPSEEK_HEADER_SIZE, prompt, prompt_len);

    if (net_set_device("wlan1") < 0)
        return -3;
    if (deepseek_ensure_socket() < 0)
        return -3;
    if (net_socket_sendto(g_socket_fd, bridge_ip, bridge_port, packet,
                          DEEPSEEK_HEADER_SIZE + prompt_len) < 0) {
        /* Keep the bound UDP endpoint even when one transmission fails.
         * A transient device/ARP error is not a socket-lifetime event, and
         * closing here reintroduced the second-request create/bind cycle. */
        return -4;
    }

    g_request_id = request_id;
    g_request_start = time_seconds();
    g_request_active = 1;
    return 0;
}

/* Returns 0 while pending, a positive answer length on success, or a
 * negative error/timeout. This function never waits or polls USB itself. */
int deepseek_api_poll(char *answer, int answer_capacity)
{
    char reply[1400];
    struct net_sockaddr source;
    int received;

    if (!answer || answer_capacity < 2)
        return -1;
    if (!g_request_active)
        return -6;

    /* The desktop can be the only runnable task, so the scheduler's idle USB
     * hook is not guaranteed to run. Progress the AIC async RX transfer using
     * its dedicated bounded syscall before checking the UDP slot. */
    (void)net_poll_rx_step();
    received = net_socket_recvfrom(g_socket_fd, reply, sizeof(reply), &source);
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

    if ((uint32_t)(time_seconds() - g_request_start) >=
        DEEPSEEK_TIMEOUT_SECONDS) {
        g_request_active = 0;
        answer[0] = 0;
        return -5;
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
