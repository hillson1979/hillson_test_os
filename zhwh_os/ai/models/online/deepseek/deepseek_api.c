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

/* Send one prompt to the Windows DeepSeek bridge.  The caller supplies the
 * bridge address and receives a NUL-terminated UTF-8 answer. */
int deepseek_api_request(const char *bridge_ip, int bridge_port,
                         uint32_t request_id, const char *prompt,
                         char *answer, int answer_capacity)
{
    char packet[512];
    int prompt_len = 0;

    if (!bridge_ip || !prompt || !answer || answer_capacity < 2)
        return -1;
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

    /* The DeepSeek bridge is reached through Wi-Fi.  Bind a stable local
     * source port so the Windows bridge replies to the same UDP endpoint
     * that HillsonOS is listening on. */
    if (net_set_device("wlan1") < 0 || net_bind_udp(45001) < 0)
        return -3;

    if (net_send_udp(bridge_ip, bridge_port, packet,
                     DEEPSEEK_HEADER_SIZE + prompt_len) < 0)
        return -4;

    /* Do not call net_poll_rx() here.  USB/Wi-Fi polling is owned by the
     * kernel/idle path and a synchronous poll from the AI command path can
     * block the desktop indefinitely.  Poll only the bounded UDP receive
     * queue and yield between attempts. */
    {
        uint32_t start = time_seconds();
        for (;;) {
            char reply[1400];
            int received = net_recv_udp(reply, sizeof(reply));

            if (received > DEEPSEEK_HEADER_SIZE &&
                reply[0] == DEEPSEEK_MAGIC_0 &&
                reply[1] == DEEPSEEK_MAGIC_1 &&
                reply[2] == DEEPSEEK_MAGIC_2 &&
                reply[3] == DEEPSEEK_MAGIC_3) {
                int payload = received - DEEPSEEK_HEADER_SIZE;
                if (payload >= answer_capacity)
                    payload = answer_capacity - 1;
                memcpy(answer, reply + DEEPSEEK_HEADER_SIZE, payload);
                answer[payload] = 0;
                return payload;
            }

            if ((uint32_t)(time_seconds() - start) >= 60u)
                break;

            yield();
        }
    }

    answer[0] = 0;
    return -5;
}
