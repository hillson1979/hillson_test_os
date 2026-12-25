/**
 * @file netdebug.c
 * @brief 以太网调试接口 - 通过 UDP 发送内核调试信息
 *
 * 功能：
 * - 通过 UDP 广播调试消息到网络
 * - 支持远程日志查看
 * - 可选的过滤和级别控制
 * - 循环缓冲区避免消息丢失
 */

#include "types.h"
#include <stdarg.h>
#include "net.h"
#include "../include/printf.h"
#include "../include/string.h"
#include "../include/kmalloc.h"
#include <kernel/task.h>

// ==================== 配置 ====================

// 网络调试端口
#define NETDEBUG_PORT  9999    // UDP 端口

// 缓冲区配置
#define NETDEBUG_BUF_SIZE  2048    // 单条消息最大长度
#define NETDEBUG_MSG_QUEUE_SIZE 128 // 环形日志队列大小
#define NETDEBUG_FLUSH_BUDGET 1     // never burst diagnostics into the data TX queue
#define NETDEBUG_FLUSH_INTERVAL ((PIT_FREQUENCY / 20u) ? \
                                 (PIT_FREQUENCY / 20u) : 1u)
#define NETDEBUG_FLUSH_POLL_INTERVAL 256u

// 调试级别
typedef enum {
    NETDEBUG_LEVEL_ERROR = 0,
    NETDEBUG_LEVEL_WARN  = 1,
    NETDEBUG_LEVEL_INFO  = 2,
    NETDEBUG_LEVEL_DEBUG = 3,
} netdebug_level_t;

// ==================== 数据结构 ====================

/**
 * @brief 调试消息结构
 */
typedef struct {
    int level;                  // 消息级别
    char message[NETDEBUG_BUF_SIZE];  // 消息内容
    uint32_t len;               // 消息长度
    uint32_t timestamp;         // 时间戳（可选）
} netdebug_msg_t;

/**
 * @brief 网络调试上下文
 */
typedef struct {
    int enabled;                // 是否启用
    int min_level;              // 最低输出级别
    uint32_t dest_ip;           // 目标 IP 地址（0 = 广播）
    uint16_t dest_port;         // 目标端口

    // 消息队列
    netdebug_msg_t msg_queue[NETDEBUG_MSG_QUEUE_SIZE];
    int queue_head;             // 队列头
    int queue_tail;             // 队列尾
    int queue_count;            // 队列中消息数

    // 统计信息
    uint32_t total_sent;        // 总发送消息数
    uint32_t total_dropped;     // 丢弃消息数
    uint32_t total_bytes;       // 总发送字节数
} netdebug_context_t;

// ==================== 全局变量 ====================

static netdebug_context_t netdebug_ctx = {
    .enabled = 0,               // 默认禁用
    .min_level = NETDEBUG_LEVEL_INFO,
    .dest_ip = 0xFFFFFFFF,      // 默认广播到 255.255.255.255
    .dest_port = NETDEBUG_PORT,
    .queue_head = 0,
    .queue_tail = 0,
    .queue_count = 0,
    .total_sent = 0,
    .total_dropped = 0,
    .total_bytes = 0,
};

// 网络设备指针（延迟初始化）
static net_device_t *netdebug_dev = NULL;
static uint32_t netdebug_arp_target;
static uint32_t netdebug_last_arp_request;
static int netdebug_arp_started;
static uint32_t netdebug_last_flush_tick;
static uint32_t netdebug_polls_since_flush;

// ==================== 内部辅助函数 ====================

/**
 * @brief 格式化输出到缓冲区（简化的 vsnprintf）
 */
int netdebug_vsnprintf(char *buf, int size, const char *fmt, va_list args) {
    int len = 0;

    while (*fmt && len < size - 1) {
        if (*fmt != '%') { buf[len++] = *fmt++; continue; }
        fmt++; if (*fmt == '\0') break;

        /* Parse width and flags */
        int zero_pad = 0, width = 0;
        if (*fmt == '0') { zero_pad = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        if (*fmt == 'l') fmt++; /* skip 'l' prefix */

        char type = *fmt++;

        if (type == 's') {
            const char *s = va_arg(args, const char*);
            if (!s) s = "(null)";
            while (*s && len < size - 1) buf[len++] = *s++;
        } else if (type == 'd' || type == 'u') {
            int val = va_arg(args, int);
            char tmp[16]; int i = 0, neg = 0;
            if (val < 0) { neg = 1; val = -val; }
            if (val == 0) tmp[i++] = '0';
            else while (val > 0 && i < 15) { tmp[i++] = '0' + (val % 10); val /= 10; }
            if (neg) tmp[i++] = '-';
            while (i < width) tmp[i++] = zero_pad ? '0' : ' ';
            while (i > 0 && len < size - 1) buf[len++] = tmp[--i];
        } else if (type == 'x' || type == 'X') {
            uint32_t val = va_arg(args, uint32_t);
            char tmp[16]; int i = 0;
            if (val == 0) tmp[i++] = '0';
            else while (val > 0 && i < 15) { int d = val & 0xF; tmp[i++] = (d < 10) ? ('0'+d) : ('A'+d-10); val >>= 4; }
            while (i < width) tmp[i++] = zero_pad ? '0' : ' ';
            while (i > 0 && len < size - 1) buf[len++] = tmp[--i];
        } else if (type == 'p') {
            uint32_t val = va_arg(args, uint32_t);
            char tmp[16]; int i = 0;
            if (val == 0) { buf[len++] = '0'; buf[len++] = 'x'; buf[len++] = '0'; }
            else {
                while (val > 0 && i < 15) { int d = val & 0xF; tmp[i++] = (d < 10) ? ('0'+d) : ('A'+d-10); val >>= 4; }
                buf[len++] = '0'; buf[len++] = 'x';
                while (i > 0 && len < size - 1) buf[len++] = tmp[--i];
            }
        } else if (type == 'c') {
            buf[len++] = (char)va_arg(args, int);
        } else if (type == '%') {
            buf[len++] = '%';
        } else {
            buf[len++] = '%'; if (len < size - 1) buf[len++] = type;
        }
    }

    buf[len] = '\0';
    return len;
}

/**
 * @brief 添加消息到队列
 */
static int netdebug_enqueue(int level, const char *message, uint32_t len) {
    if (!netdebug_ctx.enabled) {
        return -1;
    }

    // 检查级别过滤
    if (level < netdebug_ctx.min_level) {
        return -1;
    }

    /* Keep the newest diagnostics.  Printer raster transmission can produce
     * logs faster than the Wi-Fi TX queue can send UDP packets; when this
     * ring is full, evict the oldest entry instead of rejecting all new
     * state/error messages until the backlog drains. */
    if (netdebug_ctx.queue_count >= NETDEBUG_MSG_QUEUE_SIZE) {
        netdebug_ctx.total_dropped++;
        netdebug_ctx.queue_head =
            (netdebug_ctx.queue_head + 1) % NETDEBUG_MSG_QUEUE_SIZE;
        netdebug_ctx.queue_count--;
    }

    // 添加消息到队列
    netdebug_msg_t *msg = &netdebug_ctx.msg_queue[netdebug_ctx.queue_tail];
    msg->level = level;
    msg->len = (len > NETDEBUG_BUF_SIZE - 1) ? NETDEBUG_BUF_SIZE - 1 : len;
    memcpy(msg->message, message, msg->len);
    msg->message[msg->len] = '\0';

    // 更新队列指针
    netdebug_ctx.queue_tail = (netdebug_ctx.queue_tail + 1) % NETDEBUG_MSG_QUEUE_SIZE;
    netdebug_ctx.queue_count++;

    return 0;
}

/**
 * @brief 发送队列中的一条消息
 */
static int netdebug_send_one(netdebug_msg_t *msg) {
    net_device_t *current_dev = net_device_get_default();
    uint32_t dest_ip;
    uint32_t next_hop;

    /* Wi-Fi may become the default device only after `wifi connect`. */
    if (!current_dev || !current_dev->send || !current_dev->ip_addr ||
        !current_dev->netmask) {
        netdebug_dev = NULL;
        return -1;
    }
    netdebug_dev = current_dev;

    // 发送 UDP 数据包
    dest_ip = netdebug_ctx.dest_ip;

    /* Do not hand every queued log line to ip_output while the collector's
     * MAC address is unknown.  Each such call would otherwise consume one
     * of the eight generic ARP-pending slots and eventually return -EAGAIN.
     * Keep the messages in netdebug's own queue and resolve one neighbour. */
    if (dest_ip != 0xffffffffu &&
        (dest_ip & 0xf0000000u) != 0xe0000000u) {
        if ((dest_ip & netdebug_dev->netmask) ==
            (netdebug_dev->ip_addr & netdebug_dev->netmask))
            next_hop = dest_ip;
        else
            next_hop = netdebug_dev->gateway;
        if (!next_hop)
            return -1;
        if (!arp_cache_contains(next_hop)) {
            if (!netdebug_arp_started || netdebug_arp_target != next_hop ||
                (uint32_t)(ticks - netdebug_last_arp_request) >=
                    (PIT_FREQUENCY / 4u)) {
                arp_send_request(netdebug_dev, next_hop);
                netdebug_arp_target = next_hop;
                netdebug_last_arp_request = ticks;
                netdebug_arp_started = 1;
            }
            return -1;
        }
        netdebug_arp_started = 0;
    }

    int ret = udp_output(netdebug_dev, dest_ip,
                         NETDEBUG_PORT,  // 源端口
                         netdebug_ctx.dest_port,  // 目标端口
                         (uint8_t*)msg->message,
                         msg->len);

    if (ret >= 0) {
        netdebug_ctx.total_sent++;
        netdebug_ctx.total_bytes += msg->len;
    }

    return ret;
}

/**
 * @brief 刷新消息队列（发送所有挂起的消息）
 */
static int netdebug_flush_queue(void) {
    int budget = NETDEBUG_FLUSH_BUDGET;
    int sent = 0;
    while (netdebug_ctx.queue_count > 0 && budget-- > 0) {
        netdebug_msg_t *msg = &netdebug_ctx.msg_queue[netdebug_ctx.queue_head];
        if (netdebug_send_one(msg) < 0)
            break;

        // 移动队列头
        netdebug_ctx.queue_head = (netdebug_ctx.queue_head + 1) % NETDEBUG_MSG_QUEUE_SIZE;
        netdebug_ctx.queue_count--;
        sent++;
    }
    return sent;
}

// ==================== 公共 API ====================

/**
 * @brief 初始化网络调试接口
 */
int netdebug_init(void) {
    printf("[netdebug] Initializing network debug interface...\n");

    // 初始化上下文
    memset(&netdebug_ctx, 0, sizeof(netdebug_ctx));
    netdebug_ctx.enabled = 0;  // 默认禁用，需要手动启用
    netdebug_ctx.min_level = NETDEBUG_LEVEL_INFO;
    netdebug_ctx.dest_ip = 0xFFFFFFFF;  // 默认广播
    netdebug_ctx.dest_port = NETDEBUG_PORT;
    netdebug_dev = NULL;
    netdebug_arp_target = 0;
    netdebug_last_arp_request = 0;
    netdebug_arp_started = 0;
    netdebug_last_flush_tick = 0;
    netdebug_polls_since_flush = 0;

    printf("[netdebug] Network debug interface initialized\n");
    printf("[netdebug]   Default destination: %d.%d.%d.%d:%d\n",
           (netdebug_ctx.dest_ip >> 24) & 0xFF,
           (netdebug_ctx.dest_ip >> 16) & 0xFF,
           (netdebug_ctx.dest_ip >> 8) & 0xFF,
           netdebug_ctx.dest_ip & 0xFF,
           netdebug_ctx.dest_port);

    return 0;
}

/**
 * @brief 启用/禁用网络调试
 */
void netdebug_enable(int enable) {
    netdebug_ctx.enabled = enable;
    printf("[netdebug] Debug output %s\n", enable ? "enabled" : "disabled");
}

/**
 * @brief 设置调试级别
 */
void netdebug_set_level(int level) {
    if (level >= NETDEBUG_LEVEL_ERROR && level <= NETDEBUG_LEVEL_DEBUG) {
        netdebug_ctx.min_level = level;
    }
}

/**
 * @brief 设置目标 IP 地址
 */
void netdebug_set_dest(uint32_t ip, uint16_t port) {
    if (netdebug_ctx.dest_ip != ip) {
        netdebug_arp_target = 0;
        netdebug_last_arp_request = 0;
        netdebug_arp_started = 0;
    }
    netdebug_ctx.dest_ip = ip;
    netdebug_ctx.dest_port = port;
}

void netdebug_reset_pending(void) {
    if (netdebug_ctx.queue_count > 0)
        netdebug_ctx.total_dropped += (uint32_t)netdebug_ctx.queue_count;
    netdebug_ctx.queue_head = 0;
    netdebug_ctx.queue_tail = 0;
    netdebug_ctx.queue_count = 0;
    netdebug_last_flush_tick = 0;
    netdebug_polls_since_flush = 0;
}

void netdebug_poll_now(void) {
    if (!netdebug_ctx.enabled || netdebug_ctx.queue_count <= 0)
        return;
    if (netdebug_flush_queue() > 0) {
        netdebug_last_flush_tick = ticks;
        netdebug_polls_since_flush = 0;
    }
}

void netdebug_poll(void) {
    if (!netdebug_ctx.enabled || netdebug_ctx.queue_count <= 0)
        return;

    /* UDP diagnostics share the AIC8800DC's eight-entry data TX queue with
     * the printer TCP stream.  A tight log flush can otherwise make the
     * actual IPP packet fail with -EAGAIN. */
    if (netdebug_last_flush_tick != 0 &&
        (uint32_t)(ticks - netdebug_last_flush_tick) <
            NETDEBUG_FLUSH_INTERVAL &&
        ++netdebug_polls_since_flush < NETDEBUG_FLUSH_POLL_INTERVAL)
        return;
    if (netdebug_flush_queue() > 0) {
        netdebug_last_flush_tick = ticks;
        netdebug_polls_since_flush = 0;
    }
}

/**
 * @brief 核心调试输出函数（类似 printf）
 */
void netdebug_printf(int level, const char *fmt, ...) {
    if (!netdebug_ctx.enabled) {
        return;
    }

    // 级别过滤
    if (level < netdebug_ctx.min_level) {
        return;
    }

    // 格式化消息
    char buffer[NETDEBUG_BUF_SIZE];
    va_list args;
    va_start(args, fmt);
    int len = netdebug_vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    // 添加到队列
    netdebug_enqueue(level, buffer, len);

    /* Queue only.  Network progress paths call netdebug_poll(). */
}

/**
 * @brief 打印调试统计信息
 */
void netdebug_stats(void) {
    printf("[netdebug] === Statistics ===\n");
    printf("[netdebug]   Enabled: %s\n", netdebug_ctx.enabled ? "Yes" : "No");
    printf("[netdebug]   Level: %d\n", netdebug_ctx.min_level);
    printf("[netdebug]   Destination: %d.%d.%d.%d:%d\n",
           (netdebug_ctx.dest_ip >> 24) & 0xFF,
           (netdebug_ctx.dest_ip >> 16) & 0xFF,
           (netdebug_ctx.dest_ip >> 8) & 0xFF,
           netdebug_ctx.dest_ip & 0xFF,
           netdebug_ctx.dest_port);
    printf("[netdebug]   Total sent: %u\n", netdebug_ctx.total_sent);
    printf("[netdebug]   Total dropped: %u\n", netdebug_ctx.total_dropped);
    printf("[netdebug]   Total bytes: %u\n", netdebug_ctx.total_bytes);
    printf("[netdebug]   Queue depth: %d/%d\n",
           netdebug_ctx.queue_count, NETDEBUG_MSG_QUEUE_SIZE);
}

// ==================== 便捷 API ====================

/**
 * @brief ERROR 级别输出
 */
void netdebug_error(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buffer[NETDEBUG_BUF_SIZE];
    int len = netdebug_vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    netdebug_enqueue(NETDEBUG_LEVEL_ERROR, buffer, len);
}

/**
 * @brief WARN 级别输出
 */
void netdebug_warn(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buffer[NETDEBUG_BUF_SIZE];
    int len = netdebug_vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    netdebug_enqueue(NETDEBUG_LEVEL_WARN, buffer, len);
}

/**
 * @brief INFO 级别输出
 */
void netdebug_info(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buffer[NETDEBUG_BUF_SIZE];
    int len = netdebug_vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    netdebug_enqueue(NETDEBUG_LEVEL_INFO, buffer, len);
}

/**
 * @brief DEBUG 级别输出
 */
void netdebug_debug(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buffer[NETDEBUG_BUF_SIZE];
    int len = netdebug_vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    netdebug_enqueue(NETDEBUG_LEVEL_DEBUG, buffer, len);
}

/**
 * @brief 内存转储（十六进制）
 */
void netdebug_dump(const void *ptr, uint32_t len) {
    if (!netdebug_ctx.enabled) {
        return;
    }

    const uint8_t *data = (const uint8_t*)ptr;
    const char *hex_chars = "0123456789ABCDEF";
    char line[128];

    for (uint32_t i = 0; i < len; i += 16) {
        int offset = 0;

        // 地址
        uint32_t addr = i;
        for (int shift = 28; shift >= 0; shift -= 4) {
            line[offset++] = hex_chars[(addr >> shift) & 0xF];
        }
        line[offset++] = ':';
        line[offset++] = ' ';

        // 十六进制
        for (uint32_t j = 0; j < 16; j++) {
            if (i + j < len) {
                uint8_t b = data[i + j];
                line[offset++] = hex_chars[(b >> 4) & 0xF];
                line[offset++] = hex_chars[b & 0xF];
                line[offset++] = ' ';
            } else {
                line[offset++] = ' ';
                line[offset++] = ' ';
                line[offset++] = ' ';
            }
        }

        // ASCII
        line[offset++] = ' ';
        line[offset++] = '|';
        line[offset++] = ' ';
        for (uint32_t j = 0; j < 16 && i + j < len; j++) {
            char c = data[i + j];
            line[offset++] = (c >= 32 && c < 127) ? c : '.';
        }
        line[offset] = '\0';

        // 发送这一行
        netdebug_enqueue(NETDEBUG_LEVEL_DEBUG, line, offset);
    }

    netdebug_poll();
}

/**
 * @brief 致命错误输出并停机
 */
void netdebug_panic(const char *msg) {
    netdebug_error("[PANIC] %s", msg);

    // 刷新队列
    netdebug_flush_queue();

    // 停机
    printf("[netdebug] PANIC: %s\n", msg);
    __asm__ volatile("cli");
    while (1) {
        __asm__ volatile("hlt");
    }
}
