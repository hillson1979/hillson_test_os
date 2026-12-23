#ifndef HILLSON_NET_TCP_CLIENT_H
#define HILLSON_NET_TCP_CLIENT_H

#include "types.h"

#define NET_TCP_RX_CAPACITY 4096

struct net_tcp_client {
    uint32_t remote_ip;
    uint16_t remote_port;
    uint16_t local_port;
    uint32_t send_sequence;
    uint32_t receive_sequence;
    uint32_t acknowledged_sequence;
    uint32_t receive_length;
    uint8_t receive_buffer[NET_TCP_RX_CAPACITY];
    volatile uint8_t state;
    volatile uint8_t reset;
};

int net_tcp_connect(struct net_tcp_client *client, uint32_t remote_ip,
                    uint16_t remote_port, uint32_t timeout_ticks);
int net_tcp_send(struct net_tcp_client *client, const void *data,
                 uint32_t length, uint32_t timeout_ticks);
int net_tcp_receive(struct net_tcp_client *client, void *buffer,
                    uint32_t capacity, uint32_t timeout_ticks);
int net_tcp_close(struct net_tcp_client *client, uint32_t timeout_ticks);
int net_tcp_client_input(void *device, uint32_t source_ip,
                         uint8_t *data, uint32_t length);

#endif
