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
#include "string.h"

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
    int received;

    if (!bridge_ip || !prompt || !answer || answer_capacity < 2)
        return -1;
    while (prompt[prompt_len] && prompt_len < (int)sizeof(packet) - DEEPSEEK_HEADER_SIZE - 1)
        prompt_len++;
    packet[0] = DEEPSEEK_MAGIC_0; packet[1] = DEEPSEEK_MAGIC_1;
    packet[2] = DEEPSEEK_MAGIC_2; packet[3] = DEEPSEEK_MAGIC_3;
    packet[4] = (char)(request_id >> 24); packet[5] = (char)(request_id >> 16);
    packet[6] = (char)(request_id >> 8);  packet[7] = (char)request_id;
    memcpy(packet + DEEPSEEK_HEADER_SIZE, prompt, prompt_len);

    if (net_send_udp(bridge_ip, bridge_port, packet,
                     DEEPSEEK_HEADER_SIZE + prompt_len) < 0)
        return -2;
    /* The bridge protocol is non-blocking at the kernel boundary.  Polling
     * and yielding keeps the desktop responsive while waiting for HTTPS. */
    for (int tries = 0; tries < 200; ++tries) {
        received = net_recv_udp(answer, answer_capacity - 1);
        if (received > DEEPSEEK_HEADER_SIZE) {
            int payload = received - DEEPSEEK_HEADER_SIZE;
            memmove(answer, answer + DEEPSEEK_HEADER_SIZE, payload);
            answer[payload] = 0;
            return payload;
        }
        yield();
    }
    answer[0] = 0;
    return -3;
}
