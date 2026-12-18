#include "net_socket.h"
#include "string.h"

struct udp_socket_datagram {
    uint32_t source_addr;
    uint16_t source_port;
    uint16_t length;
    uint8_t data[NET_SOCKET_DGRAM_MAX];
};

struct udp_socket_entry {
    int used;
    uint32_t owner;
    uint16_t local_port;
    uint16_t reserved;
    uint32_t head;
    uint32_t count;
    uint32_t dropped;
    struct udp_socket_datagram rx[NET_SOCKET_RX_QUEUE];
};

static struct udp_socket_entry socket_table[NET_SOCKET_MAX];
static volatile uint32_t socket_lock;

static uint32_t socket_lock_acquire(void)
{
    uint32_t flags;
    uint32_t one;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory", "cc");
    do {
        one = 1;
        __asm__ volatile("xchgl %0, %1"
                         : "+r"(one), "+m"(socket_lock) :: "memory");
    } while (one != 0);
    return flags;
}

static void socket_lock_release(uint32_t flags)
{
    __asm__ volatile("movl $0, %0" : "=m"(socket_lock) :: "memory");
    __asm__ volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
}

static struct udp_socket_entry *socket_lookup(uint32_t owner, int socket_fd)
{
    int slot = socket_fd - 1;
    if (slot < 0 || slot >= NET_SOCKET_MAX)
        return 0;
    if (!socket_table[slot].used || socket_table[slot].owner != owner)
        return 0;
    return &socket_table[slot];
}

int net_socket_create(uint32_t owner)
{
    uint32_t flags = socket_lock_acquire();
    int result = -1;
    int i;
    for (i = 0; i < NET_SOCKET_MAX; ++i) {
        if (!socket_table[i].used) {
            memset(&socket_table[i], 0, sizeof(socket_table[i]));
            socket_table[i].used = 1;
            socket_table[i].owner = owner;
            result = i + 1;
            break;
        }
    }
    socket_lock_release(flags);
    return result;
}

int net_socket_bind(uint32_t owner, int socket_fd, uint16_t port)
{
    uint32_t flags;
    struct udp_socket_entry *socket;
    int i;
    if (port == 0)
        return -1;
    flags = socket_lock_acquire();
    socket = socket_lookup(owner, socket_fd);
    if (!socket) {
        socket_lock_release(flags);
        return -1;
    }
    for (i = 0; i < NET_SOCKET_MAX; ++i) {
        if (&socket_table[i] != socket && socket_table[i].used &&
            socket_table[i].local_port == port) {
            socket_lock_release(flags);
            return -2;
        }
    }
    socket->local_port = port;
    socket->head = 0;
    socket->count = 0;
    socket->dropped = 0;
    socket_lock_release(flags);
    return 0;
}

uint16_t net_socket_local_port(uint32_t owner, int socket_fd)
{
    uint32_t flags = socket_lock_acquire();
    struct udp_socket_entry *socket = socket_lookup(owner, socket_fd);
    uint16_t port = socket ? socket->local_port : 0;
    socket_lock_release(flags);
    return port;
}

int net_socket_recvfrom(uint32_t owner, int socket_fd, void *buf, int capacity,
                        struct net_sockaddr *source)
{
    uint32_t flags;
    struct udp_socket_entry *socket;
    struct udp_socket_datagram *datagram;
    int length;
    if (!buf || capacity <= 0)
        return -2;
    flags = socket_lock_acquire();
    socket = socket_lookup(owner, socket_fd);
    if (!socket) {
        socket_lock_release(flags);
        return -2;
    }
    if (socket->count == 0) {
        socket_lock_release(flags);
        return -1; /* non-blocking: no datagram available */
    }
    datagram = &socket->rx[socket->head];
    if (capacity < (int)datagram->length) {
        /* Discard an oversized datagram so it cannot wedge later receives. */
        socket->head = (socket->head + 1) % NET_SOCKET_RX_QUEUE;
        --socket->count;
        socket_lock_release(flags);
        return -3;
    }
    length = datagram->length;
    memcpy(buf, datagram->data, (uint32_t)length);
    if (source) {
        source->addr = datagram->source_addr;
        source->port = datagram->source_port;
        source->reserved = 0;
    }
    socket->head = (socket->head + 1) % NET_SOCKET_RX_QUEUE;
    --socket->count;
    socket_lock_release(flags);
    return length;
}

int net_socket_close(uint32_t owner, int socket_fd)
{
    uint32_t flags = socket_lock_acquire();
    struct udp_socket_entry *socket = socket_lookup(owner, socket_fd);
    if (!socket) {
        socket_lock_release(flags);
        return -1;
    }
    memset(socket, 0, sizeof(*socket));
    socket_lock_release(flags);
    return 0;
}

void net_socket_close_owner(uint32_t owner)
{
    uint32_t flags = socket_lock_acquire();
    int i;
    for (i = 0; i < NET_SOCKET_MAX; ++i) {
        if (socket_table[i].used && socket_table[i].owner == owner)
            memset(&socket_table[i], 0, sizeof(socket_table[i]));
    }
    socket_lock_release(flags);
}

int net_socket_udp_input(uint32_t source_addr, uint16_t source_port,
                         uint16_t destination_port, const uint8_t *data,
                         uint32_t length)
{
    uint32_t flags;
    int i;
    if (!data || length == 0 || length > NET_SOCKET_DGRAM_MAX)
        return 0;
    flags = socket_lock_acquire();
    for (i = 0; i < NET_SOCKET_MAX; ++i) {
        struct udp_socket_entry *socket = &socket_table[i];
        struct udp_socket_datagram *datagram;
        uint32_t tail;
        if (!socket->used || socket->local_port != destination_port)
            continue;
        if (socket->count == NET_SOCKET_RX_QUEUE) {
            /* Preserve the newest traffic: discard the oldest queued packet. */
            socket->head = (socket->head + 1) % NET_SOCKET_RX_QUEUE;
            --socket->count;
            ++socket->dropped;
        }
        tail = (socket->head + socket->count) % NET_SOCKET_RX_QUEUE;
        datagram = &socket->rx[tail];
        datagram->source_addr = source_addr;
        datagram->source_port = source_port;
        datagram->length = (uint16_t)length;
        memcpy(datagram->data, data, length);
        ++socket->count;
        socket_lock_release(flags);
        return 1;
    }
    socket_lock_release(flags);
    return 0;
}
