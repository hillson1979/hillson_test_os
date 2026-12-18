#ifndef NET_SOCKET_H
#define NET_SOCKET_H

#include "types.h"

/* Small UDP socket layer used by user processes.  Addresses are stored in
 * host byte order, matching net_device_t::ip_addr and udp_output(). */
#define NET_SOCKET_MAX          16
#define NET_SOCKET_RX_QUEUE      4
#define NET_SOCKET_DGRAM_MAX  1400

struct net_sockaddr {
    uint32_t addr;
    uint16_t port;
    uint16_t reserved;
};

int net_socket_create(uint32_t owner);
int net_socket_bind(uint32_t owner, int socket_fd, uint16_t port);
uint16_t net_socket_local_port(uint32_t owner, int socket_fd);
int net_socket_recvfrom(uint32_t owner, int socket_fd, void *buf, int capacity,
                        struct net_sockaddr *source);
int net_socket_close(uint32_t owner, int socket_fd);
void net_socket_close_owner(uint32_t owner);

/* Called by udp_input().  Returns one when a socket consumed the datagram,
 * zero when no socket is bound to the destination port. */
int net_socket_udp_input(uint32_t source_addr, uint16_t source_port,
                         uint16_t destination_port, const uint8_t *data,
                         uint32_t length);

#endif
