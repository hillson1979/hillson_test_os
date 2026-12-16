#include "libuser.h"
#include "stdint.h"

#define PAYLOAD_BYTES 1024
#define DEFAULT_HOURS 72u
#define DEFAULT_PORT 46000
#define ACK_MAGIC 0x4C52524Bu /* LRRK */

struct longrun_packet {
    uint32_t magic;
    uint32_t sequence;
    uint32_t sent_seconds;
    uint32_t payload_len;
    uint32_t checksum;
    uint8_t payload[PAYLOAD_BYTES];
};

static uint32_t checksum32(const uint8_t *data, uint32_t len)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

static int parse_uint(const char *s, int fallback)
{
    int value = 0;
    if (!s || !*s) return fallback;
    while (*s >= '0' && *s <= '9') {
        value = value * 10 + (*s++ - '0');
        if (value > 1000000000) return fallback;
    }
    return value > 0 ? value : fallback;
}

static void print_u32(uint32_t value)
{
    char out[12];
    int n = 0;
    if (!value) { sys_putchar('0'); return; }
    while (value && n < (int)sizeof(out)) {
        out[n++] = (char)('0' + value % 10);
        value /= 10;
    }
    while (n) sys_putchar(out[--n]);
}

int main(int argc, char **argv)
{
    const char *server = argc > 1 ? argv[1] : "192.168.1.100";
    int port = argc > 2 ? parse_uint(argv[2], DEFAULT_PORT) : DEFAULT_PORT;
    uint32_t duration_hours = (uint32_t)(argc > 3 ? parse_uint(argv[3], DEFAULT_HOURS)
                                                   : DEFAULT_HOURS);
    if (duration_hours > 8760u) duration_hours = DEFAULT_HOURS;
    uint32_t duration = duration_hours * 60u * 60u;
    struct longrun_packet packet;
    uint8_t reply[sizeof(packet)];
    uint32_t start = time_seconds();
    uint32_t sequence = 0;
    uint32_t sent = 0, received = 0, errors = 0;
    uint32_t last_heartbeat = start;

    memset(&packet, 0, sizeof(packet));
    printf("longrun: UDP stability test starting\nserver=");
    printf(server);
    printf(" port="); print_u32((uint32_t)port);
    printf(" duration_hours="); print_u32(duration_hours); printf("\n");
    if (net_bind_udp(0) < 0) {
        printf("longrun: UDP bind failed\n");
        return 2;
    }

    while ((uint32_t)(time_seconds() - start) < duration) {
        uint32_t now = time_seconds();
        packet.magic = ACK_MAGIC;
        packet.sequence = sequence;
        packet.sent_seconds = now;
        packet.payload_len = PAYLOAD_BYTES;
        for (uint32_t i = 0; i < PAYLOAD_BYTES; ++i)
            packet.payload[i] = (uint8_t)((sequence + i * 31u) & 0xffu);
        packet.checksum = checksum32(packet.payload, PAYLOAD_BYTES);

        int sent_len = net_send_udp(server, port, (const char *)&packet,
                                    sizeof(packet));
        if (sent_len < 0) {
            ++errors;
            printf("longrun: UDP send failed; initialize the network interface first\n");
            printf("longrun: aborting instead of running the requested duration\n");
            return 3;
        } else {
            ++sent;
            int got = -1;
            /* UDP receive is non-blocking.  Poll the selected device and
             * yield between attempts so a Wi-Fi interrupt or another task can
             * make progress without turning one lost packet into a hang. */
            uint32_t wait_start = time_seconds();
            for (int tries = 0; tries < 200 &&
                 (uint32_t)(time_seconds() - wait_start) < 10u; ++tries) {
                (void)net_poll_rx();
                got = net_recv_udp((char *)reply, sizeof(reply));
                if (got >= 0) break;
                yield();
            }
            if (got < 20) {
                ++errors;
                printf("longrun: no UDP reply; check network and Windows server\n");
                printf("longrun: aborting instead of running the requested duration\n");
                return 4;
            } else {
                struct longrun_packet *ack = (struct longrun_packet *)reply;
                if (ack->magic != ACK_MAGIC || ack->sequence != sequence ||
                    ack->payload_len != PAYLOAD_BYTES ||
                    ack->checksum != packet.checksum ||
                    checksum32(ack->payload, PAYLOAD_BYTES) != ack->checksum) {
                    ++errors;
                    printf("longrun: invalid UDP reply; aborting test\n");
                    return 5;
                } else {
                    ++received;
                }
            }
        }

        ++sequence;
        if ((uint32_t)(now - last_heartbeat) >= 60u) {
            printf("longrun: heartbeat elapsed_s=");
            print_u32(now - start);
            printf(" sent="); print_u32(sent);
            printf(" received="); print_u32(received);
            printf(" errors="); print_u32(errors); printf("\n");
            last_heartbeat = now;
        }
        yield();
    }

    printf("longrun: complete sent="); print_u32(sent);
    printf(" received="); print_u32(received);
    printf(" errors="); print_u32(errors); printf("\n");
    return errors ? 1 : 0;
}
