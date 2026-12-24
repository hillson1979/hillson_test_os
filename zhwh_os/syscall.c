// syscall.c
#include "vga.h"
#include "interrupt.h"
#include "printf.h"
#include "task.h"
#include "multiboot2.h"
#include "highmem_mapping.h"
#include "page.h"
#include "lapic.h"
#include "date.h"
#include "net.h"
#include "net_socket.h"
#include "font8x8.h"
#include "pci.h"
#include "x86/io.h"  // ???? ???????????????outl/inl ??????
#include "elf.h"
#include "string.h"
#include "fs.h"
#include "mm.h"
#include "usb_display.h"
#include "mm/user_vm.h"
#include <kernel/rtl8188eu_wifi.h>
#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include "ebpf/ebpf_kernel.h"
#include "tty.h"
#include "driver/printer/discovery.h"
#include "driver/printer/printer_log.h"
#include "netdebug.h"
#include "driver/printer/hp_laserjet_mfp_m30w/hp_laserjet_mfp_m30w.h"

extern uint32_t ticks;
#ifndef PIT_FREQUENCY
#define PIT_FREQUENCY 100u
#endif

/* A syscall must not depend exclusively on PIT progress.  This is only a
 * short best-effort drain for an already-full asynchronous network queue. */
#define SYS_UDP_RETRY_PROGRESS_LIMIT 512u

static uint32_t graph_trace_clock(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (lo >> 10) | (hi << 22);
}

#define SYS_USB_INIT 83
#define SYS_USB_LOG_SAVE 84
#define SYS_USB_LOG_PAGE 90
#define SYS_USB_STATUS 85
#define SYS_USB_LOG_DISPLAY 86
#define SYS_AI_LOG_APPEND 91
#define SYS_AI_LOG_SAVE 92
#define SYS_AI_LOG_READ 94
#define SYS_NET_IFINFO 95
#define SYS_EBPF_READ_EVENT 96
#define SYS_REBOOT 93
#define SYS_GRAPH_GET_DISPLAY_INFO 87
#define SYS_GRAPH_PRESENT 88
#define SYS_PRINTER_SCAN 110
#define SYS_PRINTER_LIST 111
#define SYS_PRINTER_STATUS 112
#define SYS_PRINTER_TEST 113
#define SYS_PRINTER_PRINT_TEXT 114
#define PRINTER_TEXT_MAX 4096u

// PCI ???????????? I/O ??????
#define CONFIG_ADDRESS 0xCF8
#define CONFIG_DATA    0xCFC

// ?????????????????????
#define SYS_NET_PING 30
#define SYS_NET_IFCONFIG 31
#define SYS_WIFI_SCAN 32
#define SYS_WIFI_CONNECT 33
#define SYS_WIFI_DISCONNECT 34
#define SYS_WIFI_STATUS 35
#define SYS_WIFI_INIT 36
#define SYS_WIFI_FW_BEGIN 37
#define SYS_WIFI_FW_CHUNK 38
#define SYS_WIFI_FW_END 39
#define SYS_WIFI_LOAD_FIRMWARE 40
#define SYS_WIFI_CONNECT_LOG 54
//#define SYS_EXECV 41  // ????????????
#define SYS_NET_BIND 52       // ???? ?????? UDP ??????
#define SYS_NET_RECV_UDP 53    // ???? ?????? UDP ??????
#define UDP_RX_BUF_SIZE (200 * 1024)  // 200KB??????????????????????????????
#define SYS_LSPCI 42  // ???? ???????????????PCI ??????
#define SYS_NET_INIT_RTL8139 43  // ???? ?????????????????? RTL8139
#define SYS_NET_INIT_E1000 44   // ???? ?????????????????? E1000
#define SYS_NET_SEND_UDP 45     // ???? ???????????????UDP ???
#define SYS_NET_SET_DEVICE 46   // ???? ???????????????????????????
#define SYS_NET_POLL_RX 47      // ???? ??????RX???????????????
#define SYS_NET_POLL_RX_STEP 103 // bounded AIC Wi-Fi receive progress
#define SYS_SOCKET 104
#define SYS_SOCKET_BIND 105
#define SYS_SOCKET_SENDTO 106
#define SYS_SOCKET_RECVFROM 107
#define SYS_SOCKET_CLOSE 108
#define SYS_NET_ARP_CONTROL 109
#define SYS_NET_DUMP_REGS 48     // ???? ???????????????????????????
#define SYS_NET_ARP 49           // ???? ARP ????????????????????? ARP ?????????
#define SYS_NET_DUMP_RX_REGS 50 // ???? ?????? RX ?????????????????????
#define SYS_NET_IFUP 51        // ???? ??????????????????
//#define SYS_NET_RAW_DUMP_RX_DESC 52  // ???? ???????????????
#define SYS_MSI_TEST 60        // ???? MSI ??????
#define SYS_NET_LOOPBACK_TEST 61  // ???? E1000 ?????? loopback ??????????????????
#define SYS_NET_LOOPBACK_TEST_INT 62  // ???? E1000 ?????? loopback ??????????????????

// GUI ????????????
#define SYS_GUI_FB_INFO 70      // ????????????????????????
#define SYS_GUI_FB_BLIT 71      // ???????????????????????????
#define SYS_GUI_INPUT_READ 72   // ????????????????????????
#define SYS_USB_MOUSE_POLL 73   // ?????? USB ????????????
#define SYS_USB_MOUSE_INFO 76
#define SYS_CHERRYUSB_MOUSE_READ 78   // ?????? USB ??????????????????

// WiFi
static uint8_t  *fw_buf      = NULL;
static uint32_t  fw_size     = 0;
static uint32_t  fw_received = 0;
static uint32_t  fw_checksum = 0;

// USB ????????????
static int usb_mouse_x = 512;
static int usb_mouse_y = 384;
static uint8_t usb_mouse_buttons = 0;
static int mouse_last_x = -1, mouse_last_y = -1, mouse_last_buttons = -1;
static int desktop_usb_runtime_started = 0;
static char printer_text_buffer[PRINTER_TEXT_MAX];
// ???? ?????????????????????????????????????????????????????????????????????
// ???? ?????????static?????????????????????????????????
char current_net_device[16] = {0};

static uint32_t syscall_socket_owner(void)
{
    return current ? (uint32_t)current->pid : 0;
}

static int parse_ipv4_strict(const char *text, uint32_t *address)
{
    uint32_t value = 0;
    int part;
    const char *p = text;
    if (!text || !address) return -1;
    for (part = 0; part < 4; ++part) {
        uint32_t octet = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            octet = octet * 10u + (uint32_t)(*p - '0');
            if (octet > 255u) return -1;
            ++p;
            ++digits;
        }
        if (!digits) return -1;
        value = (value << 8) | octet;
        if (part != 3) {
            if (*p != '.') return -1;
            ++p;
        }
    }
    if (*p != '\0') return -1;
    *address = value;
    return 0;
}

static net_device_t *syscall_udp_device(void)
{
    int i;
    int count = net_get_device_count();
    net_device_t **devices = net_get_all_devices();
    for (i = 0; devices && i < count; ++i) {
        net_device_t *candidate = devices[i];
        if (!candidate || !candidate->send || candidate->ip_addr == 0 ||
            strcmp(candidate->name, "lo") == 0)
            continue;
        if (current_net_device[0] &&
            strcmp(candidate->name, current_net_device) != 0)
            continue;
        return candidate;
    }
    return NULL;
}


#define FW_CHUNK_SIZE   4096
#define FW_MAX_SIZE     (2 * 1024 * 1024)  // 2MB???????????????????????????Intel 677KB + Atheros??????

// 
extern task_t *current_task[];

//
extern void *kmalloc(uint32_t size);
extern void kfree(void *ptr);
extern uint32_t kernel_page_directory_phys;
extern void map_page(uint32_t pde_phys, uint32_t vaddr, uint32_t paddr, uint32_t flags);

/*
typedef struct trapframe {
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t esp_dummy;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;

    uint32_t gs;
    uint32_t fs;
    uint32_t es;
    uint32_t ds;

    uint32_t vec;
    uint32_t err;

    uint32_t eip;
    uint32_t cs;
    uint32_t eflags;
    uint32_t esp;   // user esp
    uint32_t ss;
} trapframe_t;
*/

/*  copy_from_user */
int copy_from_user(void *dst_ptr, const void *src_ptr, uint32_t n) {
    uint8_t *dst = (uint8_t *)dst_ptr;
    const uint8_t *src = (const uint8_t *)src_ptr;
    uint32_t words = n >> 2;
    __asm__ volatile ("cld; rep movsl"
                      : "+D"(dst), "+S"(src), "+c"(words)
                      :
                      : "memory");
    n &= 3u;
    for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
    return 0;
}

/* Copy a bounded NUL-terminated user string using the active address space.
 * Unlike copy_from_user(), this validates each page and never reads beyond
 * the first NUL byte. */
static int copy_user_string(char *dst, uint32_t dst_size, const char *src) {
    if (!dst || dst_size == 0 || !src) return -1;

    uint32_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    /* A userspace CR3 can live above the kernel's 8 MiB direct-map area. */
    uint32_t *pd = (uint32_t *)map_highmem_physical(cr3 & ~0xFFFu,
                                                    PAGE_SIZE, 0);
    if (!pd) {
        dst[0] = '\0';
        return -1;
    }
    uint32_t src_addr = (uint32_t)src;

    if (src_addr >= 0xC0000000u) {
        for (uint32_t i = 0; i < dst_size; ++i) {
            dst[i] = ((const char *)src_addr)[i];
            if (dst[i] == '\0') return 0;
        }
        dst[dst_size - 1] = '\0';
        return -1;
    }

    uint32_t i = 0;
    while (i < dst_size) {
        uint32_t addr = src_addr + i;
        if (addr < src_addr || addr >= 0xC0000000u) break;

        uint32_t page_off = addr & 0xFFFu;
        uint32_t pde = pd[(addr >> 22) & 0x3FFu];
        if (!(pde & 1u)) break;
        uint32_t *pt = (uint32_t *)map_highmem_physical(pde & ~0xFFFu,
                                                        PAGE_SIZE, 0);
        if (!pt) break;
        uint32_t pte = pt[(addr >> 12) & 0x3FFu];
        if (!(pte & 1u)) break;

        uint32_t phys_page = pte & ~0xFFFu;
        const char *mapped = (const char *)map_highmem_physical(phys_page, PAGE_SIZE, 0);
        if (!mapped) break;
        uint32_t chunk = PAGE_SIZE - page_off;
        if (chunk > dst_size - i) chunk = dst_size - i;
        for (uint32_t j = 0; j < chunk; ++j, ++i) {
            dst[i] = mapped[page_off + j];
            if (dst[i] == '\0') return 0;
        }
    }

    dst[0] = '\0';
    return -1;
}

/*  copy_to_user */
int copy_to_user(void *dst_ptr, const void *src_ptr, uint32_t n) {
    char *dst = (char *)dst_ptr;
    const char *src = (const char *)src_ptr;
    // ????????????????????????????????????
    for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
    return 0;
}

/* sys_write(fd, buf, len) */
static int sys_write(uint32_t fd, const char *buf, uint32_t len) {
    if (fd != 1 && fd != 2) return -1;  // ?????????stdout(1)???stderr(2)

    // ???????????????
    extern void uart_putc(char c);
    extern void console_write_char(char c);
    for (uint32_t i = 0; i < len; ++i) {
        uart_putc(buf[i]);
        /* Keep user-program stdout available through /console.log as well.
         * uart_putc() only reaches the serial port; desktop applications
         * cannot read the serial stream from inside the guest. */
        console_write_char(buf[i]);
    }
    return (int)len;
}

// ???????????????????????????user/libuser.h ???????????????
#define SYS_PRINTF 1
#define SYS_EXIT 2
#define SYS_YIELD 3
#define SYS_GET_MEM_STATS 4
#define SYS_READ_MEM 5
#define SYS_GET_MEM_USAGE 6
#define SYS_GETCHAR 7
#define SYS_PUTCHAR 8
#define SYS_GET_FRAMEBUFFER 10
#define SYS_GETCWD 9
#define SYS_WRITE 11
#define SYS_FORK 12
#define SYS_OPEN 20
#define SYS_CLOSE 21
#define SYS_READ 22
#define SYS_LSEEK 23
#define SYS_SBRK 24
#define SYS_GET_TIME 89
#define SYS_EXECV 41
#define SYS_SPAWN 63
#define SYS_TTY_CREATE 98
#define SYS_TTY_READ 99
#define SYS_TTY_BIND 100
#define SYS_EXEC_LOG_SAVE 101
#define SYS_LS_DISK 79  // list local disk directory
#define SYS_TASK_STATE 97  // 查询任务状态（父进程等待子进程退出）
#define SYS_TASK_CANCEL 102

void syscall_dispatch(struct trapframe *tf) {
     
    // printf("[syscall_dispatch] ENTER: tf=%x\n", tf);
    // printf("  eax=%d (syscall num), ebx=0x%x (arg1), ecx=0x%x (arg2), edx=0x%x (arg3)\n",
    //        tf->eax, tf->ebx, tf->ecx, tf->edx);
    // printf("  trapno=%d, eip=0x%x, cs=0x%x, ds=0x%x\n", tf->trapno, tf->eip, tf->cs, tf->ds);

    uint32_t num = tf->eax;
    uint32_t arg1 = tf->ebx;
    uint32_t arg2 = tf->ecx;
    uint32_t arg3 = tf->edx;

    /* Capture bounded syscall-entry telemetry for the kernel eBPF queue. */
    if (num != SYS_EBPF_READ_EVENT) {
        struct hillson_ebpf_event event;
        event.type = 4; /* AI_EBPF_EVENT_SYSCALL_ENTER */
        event.cpu = 0;
        event.pid = current ? (uint32_t)current->pid : 0;
        event.arg0 = num;
        event.arg1 = 0;
        (void)hillson_ebpf_emit(&event);
    }

    switch (num) {
        case SYS_PRINTER_SCAN:
            /* int 0x80 enters with interrupts disabled.  Discovery uses the
             * PIT tick counter for its deadline, so leaving IF clear turns a
             * two-second scan into an infinite loop and freezes the desktop. */
            __asm__ volatile("sti" ::: "memory");
            tf->eax = printer_discovery_scan(2u * PIT_FREQUENCY);
            __asm__ volatile("cli" ::: "memory");
            break;
        case SYS_PRINTER_LIST: {
            struct printer_discovered snapshot[PRINTER_DISCOVERY_MAX];
            int count = printer_discovery_count();
            uint32_t capacity = arg2, i;
            if (!arg1 || capacity == 0) { tf->eax = count; break; }
            if (capacity > (uint32_t)count) capacity = (uint32_t)count;
            if (capacity > PRINTER_DISCOVERY_MAX) capacity = PRINTER_DISCOVERY_MAX;
            for (i = 0; i < capacity; ++i)
                printer_discovery_get((int)i, &snapshot[i]);
            tf->eax = copy_to_user((void *)arg1, snapshot,
                                   capacity * sizeof(snapshot[0])) == 0 ?
                      (int)capacity : -1;
            break;
        }
        case SYS_PRINTER_STATUS: {
            struct printer_discovered item;
            if (printer_discovery_get((int)arg1, &item) < 0) tf->eax = -1;
            else if (arg2 && copy_to_user((void *)arg2, &item, sizeof(item)) != 0)
                tf->eax = -2;
            else tf->eax = 0;
            break;
        }
        case SYS_PRINTER_TEST: {
            struct printer_discovered item;
            int result;

            /* int 0x80 enters with IF clear.  Logging, USB TX completion and
             * all TCP deadlines need timer/USB interrupts from the very first
             * operation in this syscall. */
            __asm__ volatile("sti" ::: "memory");
            printer_log_begin();
            netdebug_info("[printer] SYS_PRINTER_TEST entered index=%d\n", (int)arg1);
            /* Make the command boundary visible before TCP work starts.  The
             * UDP path is asynchronous, so this cannot wait on the NIC. */
            printer_log_poll_now();
            if (printer_discovery_get((int)arg1, &item) < 0) {
                netdebug_error("[printer] test rejected: invalid cached index=%d\n", (int)arg1);
                result = -1;
            }
            else if (item.secure) {
                netdebug_error("[printer] test rejected: IPPS/TLS endpoint unsupported\n");
                result = -20;
            }
            else {
                netdebug_info("[printer] invoking IPP driver ip=%u.%u.%u.%u port=%u path=%s\n",
                              (item.address >> 24) & 255,
                              (item.address >> 16) & 255,
                              (item.address >> 8) & 255,
                              item.address & 255, item.port, item.path);
                result = hp_laserjet_mfp_m30w_print_test_page_at(
                             item.address, item.port, item.path);
            }
            netdebug_info("[printer] SYS_PRINTER_TEST returning rc=%d\n", result);
            printer_log_finish();
            __asm__ volatile("cli" ::: "memory");
            tf->eax = result;
            break;
        }
        case SYS_PRINTER_PRINT_TEXT: {
            struct printer_discovered item;
            uint32_t length = arg3;
            int result;

            __asm__ volatile("sti" ::: "memory");
            printer_log_begin();
            netdebug_info("[printer] SYS_PRINTER_PRINT_TEXT entered index=%d bytes=%u\n",
                          (int)arg1, length);
            printer_log_poll_now();
            if (!arg2 || !length || length > PRINTER_TEXT_MAX) {
                netdebug_error("[printer] text rejected: invalid length=%u max=%u\n",
                               length, PRINTER_TEXT_MAX);
                result = -21;
            }
            else if (printer_discovery_get((int)arg1, &item) < 0) {
                netdebug_error("[printer] text rejected: invalid cached index=%d\n",
                               (int)arg1);
                result = -1;
            }
            else if (item.secure) {
                netdebug_error("[printer] text rejected: IPPS/TLS endpoint unsupported\n");
                result = -20;
            }
            else if (copy_from_user(printer_text_buffer,
                                    (const void *)arg2, length) != 0) {
                netdebug_error("[printer] text rejected: user copy failed\n");
                result = -22;
            }
            else {
                result = hp_laserjet_mfp_m30w_print_text_at(
                             item.address, item.port, item.path,
                             printer_text_buffer, length);
            }
            netdebug_info("[printer] SYS_PRINTER_PRINT_TEXT returning rc=%d\n",
                          result);
            printer_log_finish();
            __asm__ volatile("cli" ::: "memory");
            tf->eax = result;
            break;
        }
        case SYS_GET_TIME: {
            struct rtcdate now;
            cmostime(&now);
            tf->eax = now.hour * 3600u + now.minute * 60u + now.second;
            break;
        }
        case SYS_EBPF_READ_EVENT: {
            struct hillson_ebpf_event event;
            if (hillson_ebpf_read(&event) != 0) {
                tf->eax = 0;
                break;
            }
            if (copy_to_user((void *)arg1, &event, sizeof(event)) != 0)
                tf->eax = -1;
            else
                tf->eax = 1;
            break;
        }
        case SYS_PRINTF: {
            // CPU:pushf/popfEFLAGS.AC
            const char *user_fmt = (const char*)arg1;
            char kbuf[512];
            int i = 0;

            // ,SMAP
            for (i = 0; i < 511; i++) {
                char c;
                // pushf/popfEFLAGS.AC
                __asm__ volatile (
                    "pushfl\n"                    // EFLAGS
                    "orl $0x40000, (%%esp)\n"    // AC(bit 18)
                    "popfl\n"                     // EFLAGS(AC=1)

                    "movb (%1), %0\n"             //

                    "pushfl\n"
                    "andl $~0x40000, (%%esp)\n"  // AC
                    "popfl\n"                     // EFLAGS

                    : "=&r"(c)
                    : "r"(user_fmt + i)
                    : "memory", "cc"
                );
                if (c == '\0') break;
                kbuf[i] = c;
            }
            kbuf[i] = '\0';

            if (tty_write_current(kbuf, (uint32_t)i) >= 0) {
                tf->eax = i;
                break;
            }

            //   vga_putc
            for (int j = 0; j < i; j++) {
                vga_putc(kbuf[j]);
            }

            // ?????????????????????
            extern void uart_putc(char c);
            for (int j = 0; j < i; j++) {
                uart_putc(kbuf[j]);
            }

            tf->eax = i;  //
            break;
        }
        case SYS_EXIT:
            // ??????????????????
            printf("[USER] exit() called with code=%d\n", arg1);
            do_exit(arg1);
            // do_exit() 
            // 
            tf->eax = 0;
            break;
        case SYS_TASK_STATE:
            // 查询任务状态，父进程等待子进程退出时轮询用（对标 waitpid 的最小实现）
            tf->eax = do_task_state((pid_t)arg1);
            break;
        case SYS_TASK_CANCEL:
            tf->eax = do_task_cancel((pid_t)arg1);
            break;
        case SYS_TTY_CREATE:
            tf->eax = tty_create_for_current();
            break;
        case SYS_TTY_BIND:
            tf->eax = tty_bind_current((int)arg1);
            break;
        case SYS_TTY_READ: {
            char snapshot[512];
            uint32_t cap = arg3 < sizeof(snapshot) ? arg3 : sizeof(snapshot);
            int n = tty_read_output((int)arg1, snapshot, cap);
            if (n < 0) tf->eax = n;
            else if (copy_to_user((void *)arg2, snapshot, (uint32_t)n) != 0) tf->eax = -1;
            else tf->eax = n;
            break;
        }
        case SYS_EXEC_LOG_SAVE: {
            extern int tty_save_log_current(void);
            extern int vfs_mount_active(const char *mount_path);
            extern int xhci_wait_for_msc_mount(unsigned int timeout_ms);
            if (!vfs_mount_active("/usb"))
                (void)xhci_wait_for_msc_mount(3000);
            if (!vfs_mount_active("/usb")) {
                tf->eax = -1;
                break;
            }
            tf->eax = tty_save_log_current();
            printf("[syscall] exec TTY log save %s to /usb/EXEC.log\n",
                   tf->eax == 0 ? "OK" : "failed");
            break;
        }
        case SYS_YIELD: {
            /* USB host polling is owned by handle_idle_state() in task.c.
             * Running it synchronously on every userspace yield makes the
             * desktop's event loop enter xHCI/WiFi work on its syscall stack;
             * after a scan, one blocked poll freezes both keyboard and mouse. */
            extern int need_resched;
            extern task_t *current_task[];
            task_t *yielding = current_task[logical_cpu_id()];
            if (yielding && (yielding->pending_signals & (1u << 14))) {
                yielding->pending_signals &= ~(1u << 14);
                yielding->has_signal = yielding->pending_signals != 0;
                tf->eax = 0;
                do_exit(143);
                break;
            }
            need_resched = 1;
            tf->eax = 0;
            break;
        }
        case SYS_GET_MEM_STATS: {
            // 
            extern uint32_t buddy_get_total_pages(void);
            extern uint32_t buddy_get_free_pages(void);
            extern uint32_t buddy_get_used_pages(void);

            struct mem_stats {
                uint32_t total_pages;
                uint32_t free_pages;
                uint32_t used_pages;
            } *stats = (struct mem_stats*)arg1;

            if (stats) {
                stats->total_pages = buddy_get_total_pages();
                stats->free_pages = buddy_get_free_pages();
                stats->used_pages = buddy_get_used_pages();
                tf->eax = 0;
            } else {
                tf->eax = -1;
            }
            break;
        }
        case SYS_READ_MEM: {
            // 
            uint32_t addr = arg1;
            uint32_t *value = (uint32_t*)arg2;

            if (value && addr >= 0xC0000000) {
                *value = *(uint32_t*)addr;
                tf->eax = 0;
            } else {
                tf->eax = -1;
            }
            break;
        }
        case SYS_GETCHAR: {
            // 
            extern int keyboard_getchar(void);
            int c = keyboard_getchar();
            tf->eax = c;
            break;
        }
        case SYS_PUTCHAR: {
            uint8_t ch = (uint8_t)(arg1 & 0xFF);
            if (tty_write_current((const char *)&ch, 1) >= 0) {
                tf->eax = 0;
                break;
            }
            extern void vga_putc(char);
            vga_putc((char)ch);
            extern void console_write_char(char);
            console_write_char((char)ch);
            tf->eax = 0;
            break;
        }
        case SYS_GET_FRAMEBUFFER: {
            //  framebuffer 
            struct framebuffer_info {
                uint32_t addr;
                uint32_t width;
                uint32_t height;
                uint32_t pitch;
                uint8_t bpp;
            } *fb = (struct framebuffer_info*)arg1;

            if (fb && multiboot2_info_addr) {
                //  multiboot2  framebuffer 
                // Multiboot 2 info: [0-3] size, [4-7] reserved, [8+] tags
                uint32_t *mb_info_ptr = (uint32_t *)phys_to_virt(multiboot2_info_addr);
                multiboot_tag_t *tag = (multiboot_tag_t *)((uint8_t *)mb_info_ptr + 8);
                while (tag->type != MULTIBOOT_TAG_TYPE_END) {
                    if (tag->type == MULTIBOOT_TAG_TYPE_FRAMEBUFFER) {
                        multiboot_tag_framebuffer_t *fb_info = (multiboot_tag_framebuffer_t *)tag;
                        fb->addr = (uint32_t)(fb_info->framebuffer_addr & 0xFFFFFFFF);
                        fb->width = fb_info->framebuffer_width;
                        fb->height = fb_info->framebuffer_height;
                        fb->pitch = fb_info->framebuffer_pitch;
                        fb->bpp = fb_info->framebuffer_bpp;
                        tf->eax = 0;
                        break;
                    }
                    tag = (multiboot_tag_t *)((uint8_t *)tag + ((tag->size + 7) & ~7));
                }
                if (tag->type == MULTIBOOT_TAG_TYPE_END) {
                    tf->eax = -1;
                }
            } else {
                tf->eax = -1;
            }
            break;
        }
        case SYS_GETCWD: {
            // getcwd(buf, size) - 
            char *buf = (char*)arg1;
            uint32_t size = arg2;

            if (buf && size >= 2) {
                // 
                buf[0] = '/';
                buf[1] = '\0';
                tf->eax = 1;  // null
            } else {
                tf->eax = -1;  // NULL
            }
            break;
        }
        case SYS_WRITE: {
            int out_fd = (int)arg1;
            if ((out_fd == 1 || out_fd == 2) && arg2 && arg3 > 0 && arg3 <= 4096) {
                char output[4096];
                if (copy_from_user(output, (const void *)arg2, arg3) != 0) {
                    tf->eax = -1;
                    break;
                }
                int queued = tty_write_current(output, arg3);
                if (queued < 0) {
                    extern void uart_putc(char);
                    extern void console_write_char(char);
                    for (uint32_t i = 0; i < arg3; ++i) {
                        uart_putc(output[i]);
                        console_write_char(output[i]);
                    }
                    queued = (int)arg3;
                }
                tf->eax = queued;
                break;
            }
            // write(fd, buf, len) - arg1=fd, arg2=buf, arg3=len
            int fd = (int)arg1;
            const char *user_buf = (const char*)arg2;
            uint32_t len = arg3;

            static int write_count = 0;
            write_count++;

            if (fd == 1 && len < 512) {  // stdout
                char kbuf[512];
                int copied = 0;

                for (uint32_t i = 0; i < len; i++) {
                    char c;
                    __asm__ volatile (
                        "pushfl\n"
                        "orl $0x40000, (%%esp)\n"
                        "popfl\n"
                        "movb (%1), %0\n"
                        "pushfl\n"
                        "andl $~0x40000, (%%esp)\n"
                        "popfl\n"
                        : "=&r"(c)
                        : "r"(user_buf + i)
                        : "memory", "cc"
                    );
                    kbuf[i] = c;
                    copied++;
                }

                kbuf[copied] = '\0';
                printf("[USER #%d] %s", write_count, kbuf);
                tf->eax = copied;
            } else if (fd != 1 && fd != 2 && fd != 0 && user_buf && len > 0) {
                /* File handles are VFS file pointers returned by SYS_OPEN.
                 * Keep bulk copies off the kernel stack and cap one write. */
                uint32_t to_write = len < 64 * 1024 ? len : 64 * 1024;
                char *kbuf = (char *)kmalloc(to_write);
                if (!kbuf) {
                    tf->eax = -1;
                    break;
                }
                copy_from_user(kbuf, user_buf, to_write);
                extern int filp_write(struct file *, const char *, uint32_t);
                int ret = filp_write((struct file *)fd, kbuf, to_write);
                kfree(kbuf);
                tf->eax = ret;
            } else {
                tf->eax = -1;
            }
            break;
        }
        case SYS_FORK: {
            // fork()  - 
            // PID0
            extern task_t* do_fork(void);
            task_t *child = do_fork();
            if (child) {
                //  PID
                tf->eax = child->pid;
                //   printf ES 
                // printf("[fork] Parent PID=%d, Child PID=%d\n", current_task[logical_cpu_id()]->pid, child->pid);
            } else {
                // A failed fork must not look like the child's return value.
                tf->eax = (uint32_t)-1;
            }
            break;
        }
        case SYS_OPEN: {
            // open(pathname, flags)
            const char *pathname = (const char*)arg1;
            int flags = (int)arg2;
            char kpath[256];
            if (copy_user_string(kpath, sizeof(kpath), pathname) != 0) {
                printf("[syscall] SYS_OPEN: invalid or unterminated pathname at 0x%x\n",
                       (uint32_t)pathname);
                tf->eax = -1;
                break;
            }
            if (kpath[0] == '\0') {
                tf->eax = -1;
                break;
            }
            printf("[syscall] SYS_OPEN: path='%s', flags=%d\n", kpath, flags);

            //  VFS 
            extern struct file *filp_open(const char *, int);
            struct file *file = filp_open(kpath, flags);
            if (file) {
                //   fd
                //  fd 
                tf->eax = (int)file;
            } else {
                tf->eax = -1;
            }
            break;
        }
        case SYS_CLOSE: {
            // close(fd)
            int fd = (int)arg1;
            struct file *file = (struct file*)fd;

            //  VFS 
            extern int filp_close(struct file *);
            int ret = filp_close(file);
            tf->eax = ret;
            break;
        }
        case SYS_READ: {
            // read(fd, buf, len)
            int fd = (int)arg1;
            char *user_buf = (char*)arg2;
            uint32_t len = arg3;
            struct file *file = (struct file*)fd;

            if (len <= 4096)
                printf("[syscall] SYS_READ enter fd=0x%x len=%u\n", fd, len);

            if (!file || !user_buf || len == 0) {
                tf->eax = (len == 0) ? 0 : -1;
                break;
            }

            /* Keep large I/O off the kernel stack. 64 KiB amortizes syscall
             * and USB/FAT traversal overhead while remaining reclaimable. */
            uint32_t to_read = (len < 64 * 1024) ? len : 64 * 1024;
            char *kbuf = (char *)kmalloc(to_read);
            if (!kbuf) {
                tf->eax = -1;
                break;
            }

            extern int filp_read(struct file *, char *, uint32_t);
            int ret = filp_read(file, kbuf, to_read);
            if (ret > 0 && copy_to_user(user_buf, kbuf, (uint32_t)ret) != 0)
                ret = -1;
            kfree(kbuf);
            tf->eax = ret;
            if (len <= 4096)
                printf("[syscall] SYS_READ return fd=0x%x ret=%d\n", fd, ret);
            break;
        }
        case SYS_LSEEK: {
            // lseek(fd, offset, whence)
            int fd = (int)arg1;
            int offset = (int)arg2;
            int whence = (int)arg3;
            struct file *file = (struct file*)fd;

            //  VFS
            extern int filp_lseek(struct file *, int64_t, int);
            int ret = filp_lseek(file, (int64_t)offset, whence);
            tf->eax = ret;
            break;
        }
        case SYS_SBRK: {
            // sbrk(increment) ???extend user program break
            uint32_t increment = arg1;
            extern struct task_t *current_task[4];
            /* System calls run on the task selected for this logical CPU. */
            struct task_t *task = current_task[logical_cpu_id()];
            if (!task) { tf->eax = 0; break; }

            // Initialize brk ???start high to avoid desktop (0x8000000+~8MB)
            if (task->user_brk == 0)
                task->user_brk = 0x10000000;  // 256MB, above all loaded programs

            uint32_t old_brk = task->user_brk;
            if (increment == 0) { tf->eax = old_brk; break; }

            // Round up to page boundary
            uint32_t num_pages = (increment + 0xFFF) / 0x1000;
            if (num_pages == 0) num_pages = 1;
            uint32_t new_brk = old_brk + num_pages * 0x1000;
            if (new_brk < old_brk || new_brk >= 0xBF000000) {
                printf("[sbrk] rejected: old=0x%x pages=%u\n", old_brk, num_pages);
                tf->eax = 0;
                break;
            }

            /* The user heap is virtually contiguous but its physical pages do
             * not need to be. This lets AI grow without a huge buddy order. */
            extern void map_4k_page(uint32_t phys, uint32_t virt, uint32_t flags);
            int allocation_failed = 0;
            for (uint32_t i = 0; i < num_pages; i++) {
                uint32_t phys = pmm_alloc_page();
                if (!phys) {
                    printf("[sbrk] out of memory after %u/%u pages\n", i, num_pages);
                    allocation_failed = 1;
                    break;
                }
                void *page_mem = map_physical_scratch(phys);
                if (!page_mem) {
                    pmm_free_page(phys);
                    allocation_failed = 1;
                    break;
                }
                memset(page_mem, 0, 0x1000);
                uint32_t virt = old_brk + i * 0x1000;
                /* Allocate backing pages from the buddy allocator and map
                 * them into this process's private address space. */
                if (user_vm_map_page(task, virt, phys, PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0) {
                    pmm_free_page(phys);
                    allocation_failed = 1;
                    break;
                }
            }
            if (allocation_failed) { tf->eax = 0; break; }
            task->user_brk = new_brk;
            printf("[sbrk] +%u bytes, %u noncontiguous pages, virt=0x%x -> 0x%x\n",
                   increment, num_pages, old_brk, task->user_brk);
            tf->eax = old_brk;
            break;
        }
        case SYS_NET_PING: {
            // net_ping(ip_addr, device)
            // arg1: IP ???????????????
            // arg2: ????????????????????????NULL???????????????????????????
            const char *ip_str = (const char *)arg1;
            const char *dev_name = (const char *)arg2;

            // ???????????? current_net_device??????????????????????????????
            char old_device[32] = {0};
            if (dev_name != NULL && dev_name[0] != '\0') {
                // ??????????????????
                strncpy(old_device, current_net_device, sizeof(old_device) - 1);
                // ??????????????????
                strncpy(current_net_device, dev_name, sizeof(current_net_device) - 1);
                printf("[syscall] Temporarily setting device to: %s\n", current_net_device);
            }

            // ?????? IP  (a.b.c.d)
            uint32_t ip = 0;
            int parts[4];
            int part_count = 0;
            const char *p = ip_str;
            int current = 0;

            while (*p && part_count < 4) {
                if (*p == '.') {
                    parts[part_count++] = current;
                    current = 0;
                    p++;
                } else if (*p >= '0' && *p <= '9') {
                    current = current * 10 + (*p - '0');
                    p++;
                } else {
                    break;
                }
            }
            parts[part_count] = current;

            if (part_count == 3) {
                // ?????? 32 ???IP?????????????????????
                ip = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];

                // ???? ???????????????????????????IP
                printf("[syscall] Parsed IP: 0x%x (%d.%d.%d.%d)\n", ip,
                       parts[0], parts[1], parts[2], parts[3]);

                //  ping
                // ???? ?????????UDP ???????????????????????????
                extern net_device_t *net_device_get_default(void);
                extern int net_get_device_count(void);
                extern net_device_t **net_get_all_devices(void);

                net_device_t *dev = NULL;
                int count = net_get_device_count();
                net_device_t **devices = net_get_all_devices();

                // ???????????????????????????????????????????????????
                if (current_net_device[0] != '\0') {
                    printf("[syscall] Looking for device: %s\n", current_net_device);
                    for (int i = 0; i < count; i++) {
                        if (devices[i] && strcmp(devices[i]->name, current_net_device) == 0) {
                            dev = devices[i];
                            printf("[syscall] Using specified device: %s\n", dev->name);
                            break;
                        }
                    }
                    if (!dev) {
                        printf("[syscall] ERROR: Device '%s' not found\n", current_net_device);
                        tf->eax = -3;
                        break;
                    }
                } else {
                    // ?????????????????????????????????loopback???????????????????????????
                    for (int i = 0; i < count; i++) {
                        if (devices[i] && devices[i]->send != NULL) {
                            // ???????????????????????????loopback
                            if (strcmp(devices[i]->name, "lo") != 0) {
                                dev = devices[i];
                                printf("[syscall] Auto-selected device: %s\n", dev->name);
                                break;
                            }
                        }
                    }
                }

                if (!dev) {
                    printf("[syscall] No network device available\n");
                    tf->eax = -1;
                    break;
                }

                // icmp_send_echo ?????? net.h ?????????
                //  ??????4 ???ping ???
                int i;
                for (i = 0; i < 4; i++) {
                    icmp_send_echo(dev, ip, 0x1234, i + 1);
                }

                // ????????????????????????????????????????????????
                if (old_device[0] != '\0') {
                    strncpy(current_net_device, old_device, sizeof(current_net_device) - 1);
                    printf("[syscall] Restored device to: %s\n", current_net_device);
                }

                tf->eax = 0;  // ??????
            } else {
                // ??????????????????????????????IP?????????????????????
                if (old_device[0] != '\0') {
                    strncpy(current_net_device, old_device, sizeof(current_net_device) - 1);
                    printf("[syscall] Restored device to: %s\n", current_net_device);
                }
                tf->eax = -2;  // IP ????????????
            }
            break;
        }
        case SYS_NET_IFCONFIG: {
            // net_ifconfig() - ????????????????????????
            // ???? ??????????????????????????????????????????????????????????????????
            extern int net_get_device_count(void);
            extern net_device_t *net_device_get_default();

            int count = net_get_device_count();
            printf("\n=== Network Interface Configuration ===\n");
            printf("Total devices: %d\n\n", count);

            if (count == 0) {
                printf("No network device found\n");
                tf->eax = -1;
                break;
            }

            // ??????????????????
            extern net_device_t **net_get_all_devices(void);
            net_device_t **devices = net_get_all_devices();

            for (int i = 0; i < count && devices[i]; i++) {
                net_device_t *dev = devices[i];

                printf("--- Device %d ---\n", i);
                printf("Name:       %s\n", dev->name);

                // MAC ??????
                printf("MAC:        %02x:%02x:%02x:%02x:%02x:%02x\n",
                       dev->mac_addr[0], dev->mac_addr[1],
                       dev->mac_addr[2], dev->mac_addr[3],
                       dev->mac_addr[4], dev->mac_addr[5]);

                // IP ??????
                printf("IP:         %d.%d.%d.%d\n",
                       (dev->ip_addr >> 24) & 0xFF,
                       (dev->ip_addr >> 16) & 0xFF,
                       (dev->ip_addr >> 8) & 0xFF,
                       dev->ip_addr & 0xFF);

                // ????????????
                printf("Netmask:    %d.%d.%d.%d\n",
                       (dev->netmask >> 24) & 0xFF,
                       (dev->netmask >> 16) & 0xFF,
                       (dev->netmask >> 8) & 0xFF,
                       dev->netmask & 0xFF);

                // MTU
                printf("MTU:        %d bytes\n", dev->mtu);

                // ??????
                printf("Status:     UP\n");

                // ????????????
                printf("Type:       ");
                if (dev->name[0] == 'l' && dev->name[1] == 'o') {
                    printf("Loopback\n");
                } else if (dev->name[0] == 'e' && dev->name[1] == 't' && dev->name[2] == 'h') {
                    // ???????????????????????????PCI ??????????????????
                    int eth_num = dev->name[3] - '0';
                    if (eth_num >= 0) {
                        // ?????? PCI ?????????????????? eth_num ???????????????
                        pci_dev_t **pci_devices = pci_get_devices();
                        int net_count = 0;
                        int found = 0;

                        for (int j = 0; pci_devices[j] != NULL && !found; j++) {
                            pci_dev_t *pci = pci_devices[j];
                            if (pci->header.class == 0x02) {  // ????????????
                                if (net_count == eth_num) {
                                    const char *vendor = pci_get_vendor_name(pci->header.vendor_id);
                                    const char *device = pci_get_device_name(pci->header.vendor_id, pci->header.device_id);
                                    if (vendor && device) {
                                        printf("%s %s\n", vendor, device);
                                        found = 1;
                                    }
                                }
                                net_count++;
                            }
                        }

                        if (!found) {
                            printf("Ethernet\n");
                        }
                    } else {
                        printf("Ethernet\n");
                    }
                } else {
                    printf("Unknown\n");
                }

                // ???? ?????? E1000 ???IRQ ??????
                extern int e1000_irq;
                if (e1000_irq != -1) {
                    printf("IRQ:        %d\n", e1000_irq);
                }

                printf("\n");
            }

            tf->eax = 0;  // ??????
            break;
        }
        case SYS_WIFI_INIT: {
            // wifi_init() - WiFi 
            extern int atheros_init(void);
            int ret = atheros_init();
            tf->eax = ret;  // 0-1
            break;
        }
        case SYS_WIFI_SCAN: {
            extern int xhci_probe_deferred_wifi(void);
            extern void usb_init_poll(void);
            int wifi_polls;
            int ret;
            uint32_t wifi_start = ticks;

            /* The syscall gate disables IF.  Keep timer/USB IRQs alive while
             * the synchronous scan waits for firmware responses. */
            __asm__ volatile("sti" ::: "memory");

            if (aic8800dc_wifi_status() != AIC8800DC_DETECTED) {
                for (wifi_polls = 0; wifi_polls < 256; wifi_polls++) {
                    if (xhci_probe_deferred_wifi() == 0)
                        break;
                    usb_init_poll();

                    if ((uint32_t)(ticks - wifi_start) >=
                        3u * PIT_FREQUENCY)
                        break;
                }
            }
            if (aic8800dc_wifi_status() == AIC8800DC_DETECTED) {
                ret = aic8800dc_wifi_start();
                tf->eax = ret < 0 ? ret : aic8800dc_wifi_scan();
            } else {
                tf->eax = rtl8188eu_wifi_scan();
            }
            __asm__ volatile("cli" ::: "memory");
            break;
        }
        case SYS_WIFI_CONNECT: {
            // wifi_connect(ssid, password) - WiFi 
            const char *ssid = (const char *)arg1;
            const char *password = (const char *)arg2;

            // 
            char kssid[33];
            char kpassword[64];
            int i;
            int ret;
            int aic_state;
            extern int xhci_probe_deferred_wifi(void);
            extern void usb_init_poll(void);
            if (!ssid || !password) { tf->eax = -1; break; }
            for (i = 0; i < 32; i++) {
                copy_from_user(&kssid[i], &ssid[i], 1);
                if (!kssid[i]) break;
            }
            kssid[i < 32 ? i : 32] = 0;
            for (i = 0; i < 63; i++) {
                copy_from_user(&kpassword[i], &password[i], 1);
                if (!kpassword[i]) break;
            }
            kpassword[i < 63 ? i : 63] = 0;

            /*
             * Connect used to select the legacy RTL path whenever the AIC
             * adapter had not completed deferred USB enumeration yet.  That
             * made the same command fail depending on timing.  Give the
             * deferred probe a bounded three-second window, just as scan
             * does, then select the driver only from the final state.
             */
            __asm__ volatile("sti" ::: "memory");
            aic_state = aic8800dc_wifi_status();
            if (aic_state == AIC8800DC_ABSENT) {
                uint32_t start = ticks;
                while (aic_state == AIC8800DC_ABSENT &&
                       (uint32_t)(ticks - start) < 3u * PIT_FREQUENCY) {
                    (void)xhci_probe_deferred_wifi();
                    usb_init_poll();
                    aic_state = aic8800dc_wifi_status();
                }
            }
            if (aic_state == AIC8800DC_DETECTED)
                ret = aic8800dc_wifi_connect(kssid, kpassword);
            else if (aic_state == AIC8800DC_UNSUPPORTED)
                ret = -ENODEV;
            else
                ret = rtl8188eu_wifi_connect(kssid, kpassword);
            __asm__ volatile("cli" ::: "memory");
            tf->eax = ret;
            for (i = 0; i < (int)sizeof(kpassword); i++) kpassword[i] = 0;
            break;
        }
        case SYS_WIFI_DISCONNECT: {
            // wifi_disconnect() - WiFi 
            tf->eax = aic8800dc_wifi_status() != AIC8800DC_ABSENT ?
                aic8800dc_wifi_disconnect() : rtl8188eu_wifi_disconnect();
            break;
        }
        case SYS_WIFI_STATUS: {
            // wifi_status() - WiFi 
            tf->eax = aic8800dc_wifi_status() != AIC8800DC_ABSENT ?
                aic8800dc_connection_status() : rtl8188eu_wifi_status();
            break;
        }
        case SYS_WIFI_LOAD_FIRMWARE: {
            //  
            // arg1 = &struct user_buf ()

            struct user_buf {
                const void *ptr;
                uint32_t len;
            } ubuf;

            //  
            const struct user_buf *user_ubuf = (const struct user_buf *)arg1;

            //  memcpy 
            memcpy(&ubuf, user_ubuf, sizeof(ubuf));

            //  
            if (ubuf.len == 0 || ubuf.len > (2 * 1024 * 1024)) {  //  2MB
                tf->eax = -1;  // -EINVAL
                break;
            }

            //  
            uint8_t *fw_buffer = (uint8_t *)kmalloc(ubuf.len);
            if (!fw_buffer) {
                tf->eax = -2;  // -ENOMEM
                break;
            }

            //    memcpy 
            memcpy(fw_buffer, ubuf.ptr, ubuf.len);

            //   fw_buffer 
            extern uint32_t atheros_wifi_mem_base;
            extern int intel_fw_load_from_buffer(uint32_t mem_base, const uint8_t *fw_data, uint32_t fw_size);
            int ret = intel_fw_load_from_buffer(atheros_wifi_mem_base, fw_buffer, ubuf.len);

            tf->eax = ret;  // 0
            break;
        }
        // ==================== WiFi ====================
        case SYS_WIFI_FW_BEGIN: {
            // arg1 = uint32_t size
            uint32_t size = arg1;

            // 
            if (size == 0 || size > FW_MAX_SIZE) {
                tf->eax = -1;  // -EINVAL
                break;
            }

            // 
            if (fw_buf) {
                tf->eax = -2;  // -EBUSY
                break;
            }

            // 
            fw_buf = (uint8_t *)kmalloc(size);
            if (!fw_buf) {
                tf->eax = -3;  // -ENOMEM
                break;
            }

            fw_size = size;
            fw_received = 0;
            fw_checksum = 0;

            printf("[syscall] WiFi FW BEGIN: allocated %u bytes at 0x%x\n",
                   size, (uint32_t)fw_buf);

            tf->eax = 0;  // 
            break;
        }
        case SYS_WIFI_FW_CHUNK: {
            // arg1 = const void *ptr
            // arg2 = uint32_t len
            // arg3 = uint32_t offset

            const uint8_t *user_ptr = (const uint8_t *)arg1;
            uint32_t len = arg2;
            uint32_t offset = arg3;

            // 
            if (!fw_buf) {
                tf->eax = -1;  // -EINVAL
                break;
            }

            // 
            if (offset + len > fw_size) {
                printf("[syscall] WiFi FW CHUNK: offset=%u len=%u exceeds size=%u\n",
                       offset, len, fw_size);
                tf->eax = -1;
                break;
            }

            if (!user_ptr || len == 0 || len > FW_CHUNK_SIZE) {
                tf->eax = -1;
                break;
            }

            //  memcpy len  4KB
            memcpy(fw_buf + offset, user_ptr, len);

            //  checksum
            for (uint32_t i = 0; i < len; i++) {
                fw_checksum += fw_buf[offset + i];
            }

            fw_received += len;

            tf->eax = 0;  // 
            break;
        }
        case SYS_WIFI_FW_END: {
            // 

            // 
            if (!fw_buf) {
                tf->eax = -1;  // -EINVAL
                break;
            }

            // 
            if (fw_received != fw_size) {
                printf("[syscall] WiFi FW END: incomplete! received=%u expected=%u\n",
                       fw_received, fw_size);
                kfree(fw_buf);
                fw_buf = NULL;
                tf->eax = -1;
                break;
            }

            printf("[syscall] WiFi FW END: complete! size=%u checksum=0x%x\n",
                   fw_size, fw_checksum);

            //   magic
            if (fw_size < 4) {
                printf("[syscall] WiFi FW END: firmware too small!\n");
                kfree(fw_buf);
                fw_buf = NULL;
                tf->eax = -1;
                break;
            }

            // Intel  magic: 0x000000004
            //  size 

            //  WiFi 
            extern uint32_t atheros_wifi_mem_base;
            extern int intel_fw_load_from_buffer(uint32_t mem_base, const uint8_t *fw_data, uint32_t fw_size);
            int ret = intel_fw_load_from_buffer(atheros_wifi_mem_base, fw_buf, fw_size);

            // 
            kfree(fw_buf);
            fw_buf = NULL;

            tf->eax = ret;  // 
            break;
        }
        case SYS_EXECV: {
            // execv(path, argv) - 加载并执行 ELF 程序（实现见 proc/exec.c）
            tf->eax = do_execv((const char *)arg1, (char *const *)arg2, tf);
            break;
        }
        case SYS_SPAWN: {
            // spawn(path, arg) - 加载 ELF 到 JVM 任务（实现见 proc/spawn.c）
            tf->eax = do_spawn((const char *)arg1, (const char *)arg2, tf);
            break;
        }
        case SYS_LSPCI: {
            // ???? lspci - ????????????PCI ?????????????????????????????????
            printf("\n=== PCI Device List ===\n\n");

            pci_dev_t **pci_devices = pci_get_devices();
            pci_dev_t *network_devices[16];  // ??????????????????
            int net_count = 0;
            int total_count = 0;

            // ??????????????????????????????
            for (int i = 0; pci_devices[i] != NULL; i++) {
                total_count++;
            }

            // ?????????????????????????????????????????????????????????
            printf("[Non-Network Devices]\n");
            for (int i = 0; pci_devices[i] != NULL; i++) {
                pci_dev_t *pci = pci_devices[i];

                // ???? ???????????????????????? class code ??????
                // PCI Class Code ?????? offset 0x08-0x0B
                // ???????????????????????????dword
                uint32_t addr =
                    0x80000000 |
                    ((pci->bus_id & 0xFF) << 16) |
                    ((pci->dev_id & 0x1F) << 11) |
                    ((pci->fn_id & 0x7) << 8) |
                    0x08;  // offset 0x08

                outl(CONFIG_ADDRESS, addr);
                uint32_t raw_class_dword = inl(CONFIG_DATA);

                uint8_t base_class = pci->header.class;
                uint8_t subclass = pci->header.subclass;
                uint8_t prog_if = pci->header.prog_if;
                uint8_t revision = pci->header.revision_id;

                // ??????????????????????????? (Base Class = 0x02)
                // ????????????????????????????????????
                int is_network_v1 = (base_class == 0x02);  // ???????????????class ??????
                int is_network_v2 = ((raw_class_dword >> 24) == 0x02);  // ????????????
                int is_network_v3 = ((raw_class_dword >> 16) == 0x02);  // ????????????
                int is_network_v4 = ((raw_class_dword >> 8) == 0x02);   // ????????????

                int is_network = is_network_v1 || is_network_v2 || is_network_v3 || is_network_v4;

                // ???? ??????????????????????????????????????????
                static int debug_shown = 0;
                if (!debug_shown && i < 3) {
                    printf("[DEBUG] Device[%d]: raw_dword=0x%08x rev=0x%02x class=0x%02x sub=0x%02x prog=0x%02x\n",
                           i, raw_class_dword, revision, base_class, subclass, prog_if);
                    printf("[DEBUG]   Network checks: v1=%d v2=%d v3=%d v4=%d final=%d\n",
                           is_network_v1, is_network_v2, is_network_v3, is_network_v4, is_network);
                    if (i == 2) debug_shown = 1;
                }

                // ????????????????????????????????????????????????
                if (is_network) {
                    if (net_count < 16) {
                        network_devices[net_count++] = pci;
                    }
                    continue;
                }

                // ?????????????????????
                const char *vendor = pci_get_vendor_name(pci->header.vendor_id);
                const char *device = pci_get_device_name(pci->header.vendor_id, pci->header.device_id);

                printf("  [%02d] %04x:%04x %s %s\n",
                       i,
                       pci->header.vendor_id,
                       pci->header.device_id,
                       vendor ? vendor : "Unknown",
                       device ? device : "Device");
                printf("       Class: 0x%02x, IRQ: %d\n",
                       pci->header.class,
                       pci->header.u.h00.interrupt_line);
            }

            // ????????????????????????
            if (net_count > 0) {
                printf("\n[Network Devices]\n");
                for (int i = 0; i < net_count; i++) {
                    pci_dev_t *pci = network_devices[i];
                    const char *vendor = pci_get_vendor_name(pci->header.vendor_id);
                    const char *device = pci_get_device_name(pci->header.vendor_id, pci->header.device_id);

                    printf("  [%02d] %04x:%04x %s %s\n",
                           i,
                           pci->header.vendor_id,
                       pci->header.device_id,
                           vendor ? vendor : "Unknown",
                           device ? device : "Device");
                    printf("       Class: 0x%02x (Network), IRQ: %d\n",
                           pci->header.class,
                           pci->header.u.h00.interrupt_line);

                    // ???? ???????????? E1000 ?????????????????????????????? e1000_init_dev ??????
                    // if (pci->header.vendor_id == 0x8086 && pci->header.device_id == 0x1502) {
                    //     printf("[lspci] E1000 82579LM detected!\n");
                    //
                    //     // ???? ?????? pci_read_config_dword ?????? IRQ???offset 0x3C???
                    //     extern uint32_t pci_read_config_dword(unsigned bus, unsigned dev, unsigned fn, unsigned reg);
                    //     uint32_t irq_value = pci_read_config_dword(pci->bus_id, pci->dev_id, pci->fn_id, 0x3C);
                    //     uint8_t irq = irq_value & 0xFF;  // ???????????????
                    //
                    //     printf("[lspci] E1000 IRQ from PCI (offset 0x3C): %d\n", irq);
                    //
                    //     // ???? ?????? IRQ ???0 ???0xFF??????????????????11
                    //     if (irq == 0 || irq == 0xFF) {
                    //         irq = 11;
                    //         printf("[lspci] IRQ not configured, using default: %d\n", irq);
                    //     }
                    //
                    //     // ???????????????????????????IOAPIC
                    //     extern void ioapicenable(int irq, int cpu);
                    //     printf("[lspci] Registering IRQ %d to IOAPIC...\n", irq);
                    //     ioapicenable(irq, 0);
                    //     printf("[lspci] E1000 IRQ %d registered!\n", irq);
                    // }
                }
            }

            printf("\nTotal: %d PCI devices (%d network)\n", total_count, net_count);
            tf->eax = 0;
            break;
        }
        case SYS_NET_INIT_RTL8139: {
            // ???? ?????????RTL8139 ??????
            extern int rtl8139_init(void);
            int ret = rtl8139_init();
            tf->eax = ret;
            break;
        }
        case SYS_NET_INIT_E1000: {
            // ???? ?????????E1000 ??????
            // ??????: tf->ebx = ?????????????????? "eth0", "eth1"???
            const char *dev_name_user = (const char *)tf->ebx;

            if (dev_name_user == NULL) {
                printf("[syscall] ERROR: Device name is NULL\n");
                tf->eax = -1;
                break;
            }

            printf("[syscall] E1000 init: device=%s\n", dev_name_user);

            extern int e1000_init(const char *dev_name);
            int ret = e1000_init(dev_name_user);
            tf->eax = ret;
            break;
        }
        case SYS_NET_SEND_UDP: {
            // ???? ??????UDP ???
            // ??????: tf->ebx = IP??????????????? tf->ecx = ??????, tf->edx = ????????????, tf->esi = ????????????
            const char *ip_str = (const char *)tf->ebx;
            int port = (int)tf->ecx;
            const char *data = (const char *)tf->edx;
            int len = (int)tf->esi;

            /* Keep the UDP hot path quiet so console output cannot starve GUI input. */

            // 1. ?????? IP ?????????????????? 32 ?????????
            uint32_t dst_ip = 0;
            uint8_t octets[4];
            int octet_idx = 0;
            uint32_t current = 0;

            // ??????????????????
            const char *p = ip_str;
            while (*p == ' ') p++;

            for (; *p != '\0'; p++) {
                if (*p == '.') {
                    octets[octet_idx++] = (uint8_t)current;
                    current = 0;
                } else if (*p >= '0' && *p <= '9') {
                    current = current * 10 + (*p - '0');
                } else if (*p == ' ') {
                    // ???????????????????????????
                    break;
                }
            }
            octets[octet_idx] = (uint8_t)current;

            dst_ip = (octets[0] << 24) | (octets[1] << 16) | (octets[2] << 8) | octets[3];


            // 2. ??????????????????
            extern int net_get_device_count(void);
            extern net_device_t **net_get_all_devices(void);

            net_device_t *dev = NULL;
            int count = net_get_device_count();
            net_device_t **devices = net_get_all_devices();

            // ???????????????????????????????????????????????????
            if (current_net_device[0] != '\0') {
                for (int i = 0; i < count; i++) {
                    if (devices[i] && strcmp(devices[i]->name, current_net_device) == 0) {
                        dev = devices[i];
                        break;
                    }
                }
                if (!dev) {
                    printf("[syscall] ERROR: Device '%s' not found\n", current_net_device);
                    tf->eax = -3;
                    break;
                }
            } else {
                // ?????????????????????????????????loopback???????????????????????????
                for (int i = 0; i < count; i++) {
                    if (devices[i] && devices[i]->send != NULL) {
                        // ???????????????????????????loopback
                        if (strcmp(devices[i]->name, "lo") != 0) {
                            dev = devices[i];
                            printf("[syscall] Auto-selected device: %s\n", dev->name);
                            break;
                        }
                    }
                }
            }

            if (!dev) {
                printf("[syscall] No network device available\n");
                tf->eax = -2;
                break;
            }

            // 3. ?????? UDP ????????????
            extern int udp_output(net_device_t *dev, uint32_t dst_ip, uint16_t src_port,
                                 uint16_t dst_port, uint8_t *data, uint32_t len);

            // ???? ?????????????????????
            // ?????????????????????????????????(49152-65535)
            // ??????????????????????????? + (?????????????????????
            // ???????????????????????????????????????????????????????????? NAT ??????
            /* If this task bound a receive port, use it as the UDP source
             * port as well.  The old code always chose an ephemeral port,
             * so the Windows DeepSeek bridge replied to (for example)
             * 56931 while the kernel accepted only packets addressed to the
             * bound 45001 slot; the reply was silently dropped and the AI
             * window appeared frozen. */
            extern uint16_t net_get_udp_bound_port(void);
            static uint16_t udp_src_port_counter = 0;
            uint16_t bound_port = net_get_udp_bound_port();
            uint16_t src_port = bound_port ? bound_port :
                (uint16_t)(49152 + ((udp_src_port_counter++ + port) % 16384));

            int ret = udp_output(dev, dst_ip, src_port, port,
                                 (uint8_t *)data, len);
            if (ret == -EAGAIN) {
                uint32_t retry_start;
                uint32_t retry_progress = 0;

                /* int 0x80 arrives with IF clear.  Give asynchronous USB TX,
                 * RX and ARP a short, strictly bounded chance to free a queue
                 * slot.  The iteration guard is independent of PIT ticks, so
                 * a broken timer path can never freeze the terminal. */
                __asm__ volatile("sti" ::: "memory");
                retry_start = *(volatile uint32_t *)&ticks;
                do {
                    net_poll_rx(dev);
                    arp_pending_poll();
                    ret = udp_output(dev, dst_ip, src_port, port,
                                     (uint8_t *)data, len);
                } while (ret == -EAGAIN &&
                         ++retry_progress < SYS_UDP_RETRY_PROGRESS_LIMIT &&
                         (uint32_t)(*(volatile uint32_t *)&ticks - retry_start) <
                             (PIT_FREQUENCY / 2u));
                __asm__ volatile("cli" ::: "memory");
            }
            if (ret == -EAGAIN) {
                if (strcmp(dev->name, "wlan1") == 0)
                    printf("[net] UDP busy: arp_pending=%d aic_tx=%d "
                           "aic_error=%d\n", arp_pending_count(),
                           aic8800dc_tx_queue_depth(),
                           aic8800dc_tx_error());
                else
                    printf("[net] UDP busy: arp_pending=%d dev=%s\n",
                           arp_pending_count(), dev->name);
            }
            tf->eax = ret;
            break;
        }
        case SYS_NET_SET_DEVICE: {
            // ???? ?????????????????????????????????
            // ??????: tf->ebx = ???????????????????????????
            const char *dev_name = (const char *)tf->ebx;

            if (dev_name == NULL || strcmp(dev_name, "auto") == 0) {
                // ???????????????????????????????????????
                current_net_device[0] = '\0';
                printf("[syscall] Device selection: auto\n");
                tf->eax = 0;
            } else {
                // ???? ??????????????????????????????????????????????????????????????????????????????
                int i;
                for (i = 0; i < 15 && dev_name[i] != '\0'; i++) {
                    current_net_device[i] = dev_name[i];
                }
                current_net_device[i] = '\0';
                printf("[syscall] Device selection: %s (copied to kernel)\n", current_net_device);
                tf->eax = 0;
            }
            break;
        }
        case SYS_NET_POLL_RX: {
            // ???? ??????RX??????????????????
            // ???????????????loopback??????
            extern net_device_t *net_device_get_default(void);
            extern int net_get_device_count(void);
            extern net_device_t **net_get_all_devices(void);

            net_device_t *dev = NULL;
            int count = net_get_device_count();
            net_device_t **devices = net_get_all_devices();

            if (current_net_device[0] != '\0') {
                for (int i = 0; i < count; i++) {
                    if (devices[i] &&
                        strcmp(devices[i]->name, current_net_device) == 0) {
                        dev = devices[i];
                        break;
                    }
                }
            } else {
                for (int i = 0; i < count; i++) {
                    if (devices[i] && devices[i]->send != NULL &&
                        strcmp(devices[i]->name, "lo") != 0) {
                        dev = devices[i];
                        break;
                    }
                }
            }

            if (dev) {
                if (strcmp(dev->name, "wlan1") == 0) {
                    extern void usb_poll_interrupts(void);
                    usb_poll_interrupts();
                    aic8800dc_wifi_poll();
                } else if (strcmp(dev->name, "wlan0") == 0) {
                    extern void usb_poll_interrupts(void);
                    usb_poll_interrupts();
                    rtl8188eu_wifi_poll();
                } else {
                    extern void e1000_poll_rx(net_device_t *dev);
                    e1000_poll_rx(dev);
                }
            } else {
                printf("[syscall] No network device available\n");
            }

            tf->eax = 0;
            break;
        }
        case SYS_NET_POLL_RX_STEP: {
            /* Advance only the persistent AIC Wi-Fi bulk-IN transfer.  This
             * bounded step is safe for cooperative user-space polling and
             * avoids entering the full USB/HID polling path from a GUI loop. */
            aic8800dc_wifi_poll();
            arp_pending_poll();
            tf->eax = 0;
            break;
        }
        case SYS_SOCKET:
            tf->eax = net_socket_create(syscall_socket_owner());
            break;
        case SYS_SOCKET_BIND: {
            uint32_t port = tf->ecx;
            if (port == 0 || port > 65535u || !syscall_udp_device()) {
                tf->eax = -1;
                break;
            }
            tf->eax = net_socket_bind(syscall_socket_owner(), (int)tf->ebx,
                                      (uint16_t)port);
            break;
        }
        case SYS_SOCKET_SENDTO: {
            const char *user_ip = (const char *)tf->ecx;
            const void *user_data = (const void *)tf->esi;
            uint32_t port = tf->edx, length = tf->edi, destination;
            uint16_t source_port;
            char ip_text[32];
            uint8_t *packet;
            net_device_t *device;
            int result;
            if (!user_ip || !user_data || port == 0 || port > 65535u ||
                length == 0 || length > NET_SOCKET_DGRAM_MAX ||
                copy_user_string(ip_text, sizeof(ip_text), user_ip) != 0 ||
                parse_ipv4_strict(ip_text, &destination) != 0) {
                tf->eax = -1;
                break;
            }
            source_port = net_socket_local_port(syscall_socket_owner(),
                                                (int)tf->ebx);
            device = syscall_udp_device();
            if (!source_port || !device) {
                tf->eax = -3;
                break;
            }
            packet = (uint8_t *)kmalloc(length);
            if (!packet) {
                tf->eax = -2;
                break;
            }
            copy_from_user(packet, user_data, length);
            result = udp_output(device, destination, source_port,
                                (uint16_t)port, packet, length);
            kfree(packet);
            tf->eax = result;
            break;
        }
        case SYS_SOCKET_RECVFROM: {
            void *user_buffer = (void *)tf->ecx;
            int capacity = (int)tf->edx;
            struct net_sockaddr source;
            uint8_t *packet;
            int result;
            if (!user_buffer || capacity <= 0 ||
                capacity > NET_SOCKET_DGRAM_MAX) {
                tf->eax = -2;
                break;
            }
            packet = (uint8_t *)kmalloc((uint32_t)capacity);
            if (!packet) {
                tf->eax = -2;
                break;
            }
            result = net_socket_recvfrom(syscall_socket_owner(), (int)tf->ebx,
                                         packet, capacity, &source);
            if (result > 0)
                copy_to_user(user_buffer, packet, (uint32_t)result);
            if (result > 0 && tf->esi)
                copy_to_user((void *)tf->esi, &source, sizeof(source));
            kfree(packet);
            tf->eax = result;
            break;
        }
        case SYS_SOCKET_CLOSE:
            tf->eax = net_socket_close(syscall_socket_owner(), (int)tf->ebx);
            break;
        case SYS_NET_DUMP_REGS: {
            // ???? ???????????????????????????
            // ??????: tf->ebx = ?????????????????? "eth0", "eth1"???
            const char *dev_name = (const char *)tf->ebx;

            if (dev_name == NULL) {
                printf("[syscall] ERROR: Device name is NULL\n");
                tf->eax = -1;
                break;
            }

            printf("[syscall] Dumping registers for device: %s\n", dev_name);

            // ???????????????????????????????????????????????? dump ??????
            // ???????????????E1000???eth0, eth1 ??????
            if (strncmp(dev_name, "eth", 3) == 0) {
                extern void e1000_dump_regs(void);
                e1000_dump_regs();
            } else {
                printf("[syscall] ERROR: Unsupported device type: %s\n", dev_name);
                tf->eax = -1;
                break;
            }

            tf->eax = 0;
            break;
        }
        case SYS_NET_ARP: {
            // ???? ARP ?????? - ??????/?????? ARP ??????
            // arg1 (ebx) = ????????????
            // arg2 (ecx) = scan ?????? (1=??????????????? 0=?????????
            const char *dev_name = (const char *)tf->ebx;
            int scan = (int)tf->ecx;

            if (dev_name == NULL) {
                printf("[syscall] ERROR: Device name is NULL\n");
                tf->eax = -1;
                break;
            }

            // ????????????
            extern net_device_t **net_get_all_devices(void);
            extern int net_get_device_count(void);
            net_device_t **devices = net_get_all_devices();
            int count = net_get_device_count();

            net_device_t *dev = NULL;
            for (int i = 0; i < count; i++) {
                if (devices[i] && strcmp(devices[i]->name, dev_name) == 0) {
                    dev = devices[i];
                    break;
                }
            }

            if (!dev) {
                printf("[syscall] ERROR: Device '%s' not found\n", dev_name);
                tf->eax = -1;
                break;
            }

            extern void arp_show_cache(net_device_t *dev, int scan);
            arp_show_cache(dev, scan);
            tf->eax = 0;
            break;
        }
        case SYS_NET_ARP_CONTROL: {
            const char *dev_name = (const char *)tf->ebx;
            int operation = (int)tf->ecx;
            uint32_t ip = tf->edx;
            net_arp_info_t *user_entries = (net_arp_info_t *)tf->esi;
            int capacity = (int)tf->edi;
            net_device_t *dev = NULL;

            if (dev_name && *dev_name && strcmp(dev_name, "auto") != 0)
                dev = net_device_get(dev_name);
            else
                dev = syscall_udp_device();
            if (operation == NET_ARP_SHOW) {
                net_arp_info_t snapshot[ARP_TABLE_SIZE];
                int limit = capacity;
                int count;
                if (!user_entries || limit <= 0) { tf->eax = -1; break; }
                if (limit > ARP_TABLE_SIZE) limit = ARP_TABLE_SIZE;
                count = arp_cache_snapshot(snapshot, limit);
                if (count > 0 && copy_to_user(user_entries, snapshot,
                                               (uint32_t)count * sizeof(snapshot[0])) != 0) {
                    tf->eax = -1;
                    break;
                }
                tf->eax = count;
            } else if (operation == NET_ARP_RESOLVE) {
                tf->eax = dev ? arp_resolve(dev, ip) : -2;
            } else if (operation == NET_ARP_CLEAR) {
                tf->eax = arp_cache_clear(ip, ip == 0);
            } else if (operation == NET_ARP_SET_STATIC) {
                net_arp_info_t entry;
                if (!user_entries || copy_from_user(&entry, user_entries,
                                                     sizeof(entry)) != 0) {
                    tf->eax = -1;
                    break;
                }
                tf->eax = arp_cache_set_static(ip, entry.mac);
            } else {
                tf->eax = -3;
            }
            break;
        }
        case SYS_NET_DUMP_RX_REGS: {
            // ???? ?????? RX ?????????????????????
            // ??????: tf->ebx = ?????????????????? "eth0", "eth1"???
            const char *dev_name = (const char *)tf->ebx;

            if (dev_name == NULL) {
                printf("[syscall] ERROR: Device name is NULL\n");
                tf->eax = -1;
                break;
            }

            printf("[syscall] Dumping RX registers for device: %s\n", dev_name);

            // ????????????
            extern net_device_t **net_get_all_devices(void);
            extern int net_get_device_count(void);
            net_device_t **devices = net_get_all_devices();
            int count = net_get_device_count();

            net_device_t *dev = NULL;
            for (int i = 0; i < count; i++) {
                if (devices[i] && strcmp(devices[i]->name, dev_name) == 0) {
                    dev = devices[i];
                    break;
                }
            }

            if (!dev) {
                printf("[syscall] ERROR: Device '%s' not found\n", dev_name);
                tf->eax = -1;
                break;
            }

            // ???? ?????? net_dump_rx_regs?????????????????????????????? ARP ???
            extern void net_dump_rx_regs(net_device_t *dev);
            net_dump_rx_regs(dev);

            tf->eax = 0;
            break;
        }
        case SYS_NET_IFUP: {
            // ???? ??????????????????
            // arg1 (ebx) = ???????????????????????????
            const char *dev_name = (const char *)tf->ebx;

            if (dev_name == NULL) {
                printf("[syscall] ERROR: Device name is NULL\n");
                tf->eax = -1;
                break;
            }

            printf("[syscall] IFUP: device=%s\n", dev_name);

            // ?????? e1000_ifup
            extern int e1000_ifup(const char *dev_name);
            int ret = e1000_ifup(dev_name);
            tf->eax = ret;
            break;
        }
        case SYS_MSI_TEST: {
            // ???? MSI ?????? - ???????????? MSI ?????????????????????
            extern void msi_test_full_path(void);
            msi_test_full_path();
            tf->eax = 0;
            break;
        }
        case SYS_NET_LOOPBACK_TEST: {
            // ???? E1000 ?????? loopback ?????? - ?????? TX/RX/DMA??????????????????
            extern int e1000_loopback_test(void);
            int ret = e1000_loopback_test();
            tf->eax = ret;
            break;
        }
        case SYS_NET_LOOPBACK_TEST_INT: {
            // ???? E1000 ?????? loopback ?????? - ?????? TX/RX/MSI/DMA??????????????????
            extern int e1000_loopback_test_interrupt(void);
            int ret = e1000_loopback_test_interrupt();
            tf->eax = ret;
            break;
        }
        // ==================== GUI ???????????? ====================
        case SYS_GRAPH_GET_DISPLAY_INFO: {
            struct graph_display_info {
                uint32_t width, height, pitch, bytes_per_pixel;
            } info;
            extern int vbe_is_available(void);
            extern void vbe_get_resolution(uint16_t*, uint16_t*);
            extern uint16_t vbe_get_pitch(void);
            extern uint8_t vbe_get_bpp(void);
            uint16_t width, height;
            if (!vbe_is_available() || !tf->ebx) { tf->eax = -1; break; }
            vbe_get_resolution(&width, &height);
            info.width = width; info.height = height; info.pitch = vbe_get_pitch();
            info.bytes_per_pixel = vbe_get_bpp() / 8;
            tf->eax = copy_to_user((void*)tf->ebx, &info, sizeof(info));
            break;
        }
        case SYS_GRAPH_PRESENT: {
            static uint32_t graph_frames = 0;
            static uint32_t graph_total = 0;
            static uint32_t graph_epoch = 0;
            static uint32_t graph_copy_units = 0;
            static uint32_t graph_copy_max = 0;
            const uint8_t *src = (const uint8_t*)tf->ebx;
            uint32_t width = tf->ecx, height = tf->edx, src_pitch = tf->esi;
            extern int vbe_is_available(void);
            extern void vbe_get_resolution(uint16_t*, uint16_t*);
            extern uint16_t vbe_get_pitch(void);
            uint16_t fb_width, fb_height; uint32_t y, row_bytes, copy_start, copy_units;
            uint8_t *dst = (uint8_t*)0xF0000000u;
            if (!src || !vbe_is_available() || !width || !height ||
                src_pitch < width * 4u) { tf->eax = -1; break; }
            vbe_get_resolution(&fb_width, &fb_height);
            if (width > fb_width || height > fb_height) { tf->eax = -1; break; }
            row_bytes = width * 4u;
            copy_start = graph_trace_clock();
            if (src_pitch == vbe_get_pitch()) {
                if (copy_from_user(dst, src, row_bytes * height) != 0) {
                    tf->eax = -1; goto graph_present_done;
                }
            } else {
                for (y = 0; y < height; ++y) {
                    if (copy_from_user(dst + y * vbe_get_pitch(), src + y * src_pitch,
                                       row_bytes) != 0) { tf->eax = -1; goto graph_present_done; }
                }
            }
            copy_units = graph_trace_clock() - copy_start;
            graph_copy_units += copy_units;
            if (copy_units > graph_copy_max) graph_copy_max = copy_units;
            graph_frames++;
            graph_total++;
            {
                struct rtcdate now;
                cmostime(&now);
                uint32_t seconds = now.hour * 3600u + now.minute * 60u + now.second;
                if (graph_epoch == 0) graph_epoch = seconds;
                if (seconds != graph_epoch) {
                    printf("[graph-fps] frames=%u per-second, total=%u copy_avg_kcycles=%u copy_max_kcycles=%u bytes_per_frame=%u\n",
                           graph_frames, graph_total,
                           graph_copy_units / graph_frames, graph_copy_max,
                           row_bytes * height);
                    graph_frames = 0;
                    graph_copy_units = 0;
                    graph_copy_max = 0;
                    graph_epoch = seconds;
                }
            }
            tf->eax = 0;
        graph_present_done:
            break;
        }
        case SYS_GUI_FB_INFO: {
            // ????????????????????????
            // ?????????ebx = fb_info_t* (???????????????
            // ?????????eax = 0 ?????????1 ??????

            // ?????? VBE ???????????????????????????????????????
            extern int vbe_is_available(void);
            extern uint32_t vbe_get_framebuffer(void);
            extern void vbe_get_resolution(uint16_t *width, uint16_t *height);
            extern uint8_t vbe_get_bpp(void);
            extern uint16_t vbe_get_pitch(void);

            // ???????????????????????????????????????????????????????????????
            struct fb_info {
                void *fb_addr;
                uint32_t width;
                uint32_t height;
                uint32_t pitch;
                uint32_t bpp;
            } info;

            // ??????VBE ????????????
            if (!vbe_is_available()) {
                printf("[GUI FB INFO] VBE not available\n");
                tf->eax = -1;
                break;
            }

            // ????????????????????????
            uint16_t width, height;
            vbe_get_resolution(&width, &height);

            uint32_t fb_phys = vbe_get_framebuffer();
            info.fb_addr = (void *)0xF0000000;  // ???????????????????????????
            info.width = width;
            info.height = height;
            info.pitch = vbe_get_pitch();
            info.bpp = vbe_get_bpp();

            printf("[GUI FB INFO] fb_phys=0x%x, fb_virt=0x%x, %d x %d, pitch=%d, bpp=%d\n",
                   fb_phys, info.fb_addr, info.width, info.height, info.pitch, info.bpp);

            // ???? ??????: ???????????????????????????????????????VBE ??????????????????
            // vbe.c ???vbe_init_from_multiboot ???????????????0xF0000000 ?????????????????????
            // ?????????????????????USER ??????????????????????????????????????????
            printf("[GUI FB INFO] Framebuffer already mapped at 0x%x (by VBE driver)\n", 0xF0000000);


            // ?????????????????????
            struct fb_info *user_info = (struct fb_info *)tf->ebx;
            if (copy_to_user(user_info, &info, sizeof(info)) != 0) {
                tf->eax = -1;
                break;
            }

            /* Hand the screen to the desktop without saving logs to USB. */
            {
                extern void boot_console_stop(void);
                boot_console_stop();
                extern void xhci_fb_desktop_started(void);
                xhci_fb_desktop_started();
            }

            if (!desktop_usb_runtime_started) {
                extern void usb_msc_enable_runtime(int enabled);
                extern void xhci_request_msc_port_rescan(void);
                desktop_usb_runtime_started = 1;
                usb_msc_enable_runtime(1);
                xhci_request_msc_port_rescan();
                printf("[GUI] USB MSC runtime enabled; async port rescan requested\n");
            }

            tf->eax = 0;
            break;
        }
        case SYS_GUI_FB_BLIT: {
            // ???????????????????????????
            // ?????????ebx = x, ecx = y, edx = width, esi = height, edi = data (???????????????
            // ?????????eax = 0 ?????????1 ??????

            int x = (int)tf->ebx;
            int y = (int)tf->ecx;
            int width = (int)tf->edx;
            int height = (int)tf->esi;
            const uint16_t *data = (const uint16_t *)tf->edi;

            // ????????????
            if (width <= 0 || height <= 0 || data == NULL) {
                tf->eax = -1;
                break;
            }

            // ?????? VBE ??????????????????????????????
            extern int vbe_is_available(void);
            extern uint32_t vbe_get_framebuffer(void);
            extern void vbe_get_resolution(uint16_t *width, uint16_t *height);
            extern uint16_t vbe_get_pitch(void);

            // ??????VBE ????????????
            if (!vbe_is_available()) {
                tf->eax = -1;
                break;
            }

            // ????????????????????????
            uint32_t fb_addr = vbe_get_framebuffer();
            uint16_t fb_width, fb_height;
            vbe_get_resolution(&fb_width, &fb_height);
            uint16_t fb_pitch = vbe_get_pitch();

            // ??????????????????
            uint16_t *fb = (uint16_t *)fb_addr;
            uint16_t *dst = fb + y * (fb_pitch / 2) + x;

            // ?????????????????????pitch???
            for (int i = 0; i < height && (y + i) < fb_height; i++) {
                for (int j = 0; j < width && (x + j) < fb_width; j++) {
                    // ?????????????????????????????????
                    uint16_t pixel;
                    if (copy_from_user((char *)&pixel, (const char *)&data[i * width + j], 2) != 0) {
                        tf->eax = -1;
                        goto blit_done;
                    }
                    dst[i * (fb_pitch / 2) + j] = pixel;
                }
            }

            tf->eax = 0;
        blit_done:
            break;
        }
        case SYS_GUI_INPUT_READ: {

            // ?????????????????????????????????????????????            // ?????????ebx = input_event_t* (???????????????
            //         ecx = ???????????? (1=??????, 2=??????)
            // ?????????eax = 1 ????????? 0 ?????????

            static int mouse_call_count = 0;

            // ?????????????????????????????????????????????????????????
            struct input_event {
                uint32_t type;      // 1=??????, 2=??????
                int x;             // ?????? X ?????????
                int y;             // ?????? Y ?????????
                uint32_t pressed;  // ?????????????????????
            } event;

            // ???????????????????????????
            uint32_t event_type = tf->ecx;

            if (event_type == 1) {
                // ???????????? - ???????????????????????????
                extern int keyboard_scancode_available(void);
                extern int keyboard_get_scancode_nonblock(void);

                if (keyboard_scancode_available()) {
                    int scancode = keyboard_get_scancode_nonblock();
                    // F1 toggle: kernel debug overlay
                    static int f1_overlay_visible = 0;
                    if (scancode == 0x3B) {
                        if (f1_overlay_visible) {
                            // Toggle OFF: pass F1 through to userspace (editor redraws)
                            f1_overlay_visible = 0;
                            // fall through to normal event handling below
                        } else {
                            // Toggle ON: draw EHCI enumeration data overlay
                            f1_overlay_visible = 1;
                            volatile uint32_t *fb = (volatile uint32_t *)0xF0000000;
                            extern uint16_t vbe_get_pitch(void);
                            int pitch = vbe_get_pitch();
                            if (pitch > 0) {
                                int ppitch = pitch / 4;
                                // Clear screen
                                for (int dy = 0; dy < 768; dy++)
                                    for (int dx = 0; dx < 1024; dx++)
                                        fb[dy*ppitch + dx] = 0x00000000;
                                extern const unsigned char font8x8_data[95][8];
                                // === Draw USB Status ===
                                {
                                    extern int g_using_ehci, num_uhci_controllers;
                                    extern uint32_t g_ehci_qh_phys;
                                    printf("[F1] ehci=%d uhci=%d\n", g_using_ehci, num_uhci_controllers);
                                    extern int usb_mouse_get_count(void);
                                    char buf[256]; int p = 0;
                                    p = 0;
                                    { const char *t="HillsonOS USB\nUHCI="; while(*t&&p<250)buf[p++]=*t++;
                                      int v=num_uhci_controllers; if(!v)buf[p++]='0'; else{char d[8];int i=0;
                                      while(v){d[i++]='0'+v%10;v/=10;} while(i)buf[p++]=d[--i];}
                                      buf[p++]='\n'; }
                                    { const char *t="EHCI="; while(*t&&p<250)buf[p++]=*t++;
                                      int v=g_using_ehci?1:0; if(!v)buf[p++]='0'; else{char d[8];int i=0;
                                      while(v){d[i++]='0'+v%10;v/=10;} while(i)buf[p++]=d[--i];}
                                      buf[p++]='\n'; }
                                    { extern uint32_t g_ehci_cmd, g_ehci_sts;
                                      const char *t="EHCI cmd="; while(*t&&p<250)buf[p++]=*t++;
                                      unsigned v=g_ehci_cmd; char d[9];int i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(v&&i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      t="EHCI sts="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_sts; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(v&&i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      { extern unsigned g_ehci_eecp, g_ehci_legsup;
                                        const char *t="EECP="; while(*t&&p<250)buf[p++]=*t++;
                                        unsigned v=g_ehci_eecp; char d[9];int i=0;
                                        do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<2);
                                        while(i&&p<250)buf[p++]=d[--i];
                                        t=" LEG="; while(*t&&p<250)buf[p++]=*t++;
                                        v=g_ehci_legsup; i=0;
                                        do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                        while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n'; }
                                      t="FR="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_phys; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(v&&i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      t="CP="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_caps; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(v&&i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      t="C2="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_caps2; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(v&&i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      t="P="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_mouse_port; if(!v)buf[p++]='0'; else{char dd[4];int ii=0;
                                      while(v){dd[ii++]='0'+v%10;v/=10;} while(ii)buf[p++]=dd[--ii];}
                                      t=" own="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_port_owner; buf[p++]='0'+v; buf[p++]=' ';
                                      t="en="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_port_enabled; buf[p++]='0'+v; buf[p++]=' ';
                                      t="ls="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_port_speed; buf[p++]='0'+v;
                                      buf[p++]='\n'; }
                                    { extern unsigned g_ehci_portsc, g_ehci_qh_ovl,
                                        g_ehci_qh_nxt, g_ehci_qh_alt, g_ehci_td_nxt;
                                      const char *t="PSC="; while(*t&&p<250)buf[p++]=*t++;
                                      unsigned v=g_ehci_portsc; char d[9];int i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      t="QNX="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_nxt; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];
                                      t=" QAL="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_alt; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];
                                      t=" QOT="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_ovl; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];
                                      t=" QB0="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_b0; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];
                                      t=" QCU="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_qh_cur; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n';
                                      t="TNX="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_td_nxt; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n'; }
                                    { extern int g_ehci_fl_entry, g_ehci_td0_token;
                                      const char *t="FL0="; while(*t&&p<250)buf[p++]=*t++;
                                      unsigned v=g_ehci_fl_entry; char d[9];int i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];
                                      t=" TD0="; while(*t&&p<250)buf[p++]=*t++;
                                      v=g_ehci_td0_token; i=0;
                                      do{d[i++]="0123456789ABCDEF"[v&0xF];v>>=4;}while(i<8);
                                      while(i&&p<250)buf[p++]=d[--i];buf[p++]='\n'; }
                                    { extern int g_mouse_report_count;
                                      const char *t="Rpt="; while(*t&&p<250)buf[p++]=*t++;
                                      int v=g_mouse_report_count; if(!v)buf[p++]='0'; else{char d[8];int i=0;
                                      while(v){d[i++]='0'+v%10;v/=10;} while(i)buf[p++]=d[--i];}
                                      buf[p++]='\n'; }
                                    { extern int usb_mouse_get_count(void); int v=usb_mouse_get_count();
                                      const char *t="Mouse="; while(*t&&p<250)buf[p++]=*t++;
                                      if(!v)buf[p++]='0'; else{char d[8];int i=0;
                                      while(v){d[i++]='0'+v%10;v/=10;} while(i)buf[p++]=d[--i];}
                                      buf[p++]='\n'; }
                                    buf[p] = 0;
                                    int ly = 0;
                                    char *ep = buf;
                                    while (*ep && ly < 760) {
                                        char *ee = ep;
                                        while (*ee && *ee != '\n') ee++;
                                        for (int i = 0; i < (ee-ep) && i < 120; i++) {
                                            char ch = ep[i];
                                            if (ch < 32 || ch > 126) ch = ' ';
                                            const unsigned char *g = font8x8_data[(unsigned char)ch - 32];
                                            for (int r = 0; r < 8; r++) {
                                                unsigned char bits = g[r];
                                                for (int c = 0; c < 8; c++)
                                                    if (bits & (0x80 >> c))
                                                        fb[(ly+r)*ppitch + 2 + i*8 + c] = 0x0000FF00;
                                            }
                                        }
                                        ly += 10;
                                        ep = ee + 1;
                                    }
                                }
                            }
                            event.type = 0; event.x = 0; event.y = 0; event.pressed = 0;
                            copy_to_user((void*)tf->ebx, &event, sizeof(event));
                            tf->eax = 0;
                            break;
                        } // end else (overlay ON)
                    }
                    // F2/F key removed ???use netlog command instead
                    event.type = 1;
                    event.x = scancode;
                    event.y = 0;
                    event.pressed = 1;

                    // ?????????????????????
                    struct input_event *user_event = (struct input_event *)tf->ebx;
                    if (copy_to_user(user_event, &event, sizeof(event)) != 0) {
                        tf->eax = -1;
                        break;
                    }

                    tf->eax = 1;  // ?????????
                } else {
                    tf->eax = 0;  // ?????????
                }
            } else if (event_type == 2) {
                // ???? ??????B???????????????- ????????? + ????????????
                extern int usb_mouse_get_count(void);
                extern int usb_mouse_read(int mouse_index, void *report);
                extern int usb_mouse_data_available(int mouse_index);
                extern int usb_mouse_is_absolute(void);
                extern int usb_mouse_get_absolute(int *x, int *y, uint8_t *buttons);

                int new_data_from_usb = 0;

                /* Try to read USB mouse data without blocking. */
                if (usb_mouse_get_count() > 0) {
                    if (usb_mouse_data_available(0)) {
                        struct {
                            uint8_t buttons;
                            int8_t x;
                            int8_t y;
                            int8_t wheel;
                            uint8_t reserved[4];
                        } mouse_report;

                        int bytes = usb_mouse_read(0, &mouse_report);

                        if (bytes > 0) {
                            // ??????USB???????????????????????????
                            int old_buttons = usb_mouse_buttons;

                            if (usb_mouse_is_absolute()) {
                                uint8_t abs_buttons = 0;
                                usb_mouse_get_absolute(&usb_mouse_x, &usb_mouse_y,
                                                       &abs_buttons);
                                usb_mouse_buttons = abs_buttons;
                            } else {
                                usb_mouse_x += mouse_report.x;
                                usb_mouse_y -= mouse_report.y;
                                usb_mouse_buttons = mouse_report.buttons;
                            }

                            // ????????????
                            if (usb_mouse_x < 0) usb_mouse_x = 0;
                            if (usb_mouse_y < 0) usb_mouse_y = 0;
                            if (usb_mouse_x >= 1024) usb_mouse_x = 1023;
                            if (usb_mouse_y >= 768) usb_mouse_y = 767;

                            new_data_from_usb = 1;

                            (void)old_buttons;
                        } else {
                            /* no report */
                        }
                    } else {
                        /* no cached USB mouse report */
                    }
                }

                // PS/2 mouse fallback: only use it when no USB mouse/tablet
                // is present. Otherwise QEMU's default PS/2 mouse fights the
                // USB tablet absolute coordinates and makes the cursor drift.
                if (usb_mouse_get_count() == 0) {
                    int ps2_x=0, ps2_y=0, ps2_btn=0;
                    extern int ps2mouse_poll(int *x, int *y, int *btn);
                    if(ps2mouse_poll(&ps2_x, &ps2_y, &ps2_btn)){
                        event.type = 2;
                        event.x = ps2_x; event.y = ps2_y;
                        event.pressed = ps2_btn;
                        goto send_event;
                    }
                }
                // USB mouse
                if (usb_mouse_x != mouse_last_x ||
                    usb_mouse_y != mouse_last_y ||
                    (int)usb_mouse_buttons != mouse_last_buttons) {

                    event.type = 2;
                    event.x = usb_mouse_x;
                    event.y = usb_mouse_y;
                    event.pressed = usb_mouse_buttons & 0x07;  // bits: L=1, R=2, M=4
                    mouse_last_x = usb_mouse_x;
                    mouse_last_y = usb_mouse_y;
                    mouse_last_buttons = (int)usb_mouse_buttons;
                    goto send_event;
                }
                tf->eax = 0; // no USB data
                goto no_event;

            send_event:
                { struct input_event *ue = (struct input_event *)tf->ebx;
                  if(copy_to_user(ue, &event, sizeof(event))==0) tf->eax=1; else {tf->eax=-1; break;} }
                break;
            no_event:
                tf->eax = 0;
                break;
            } else {
                // ??????????????????????????????
                tf->eax = -1;
            }
            break;
        }
        case SYS_USB_MOUSE_POLL: {
            // ?????? USB ???????????????????????????????????????
            // ?????????ebx = usb_mouse_report_t* (???????????????
            // ?????????eax = 1 ????????? 0 ????????? -1 ??????

            extern int usb_mouse_get_count(void);
            extern int usb_mouse_read(int mouse_index, void *report);
            extern int usb_mouse_data_available(int mouse_index);

            static int poll_count = 0;
            poll_count++;

            if (usb_mouse_get_count() == 0) {
                tf->eax = -1;  // ????????????
                break;
            }

            int avail = usb_mouse_data_available(0);
            if (!avail) {
                tf->eax = 0;  // ?????????                break;
            }

            // ??????????????????
            struct {
                uint8_t buttons;
                int8_t x;
                int8_t y;
                int8_t wheel;
                uint8_t reserved[4];
            } mouse_report;

            int bytes = usb_mouse_read(0, &mouse_report);
            if (bytes <= 0) {
                tf->eax = -1;
                break;
            }

            // ?????????????????????
            void *user_report = (void *)tf->ebx;
            if (copy_to_user(user_report, &mouse_report, sizeof(mouse_report)) != 0) {
                tf->eax = -1;
                break;
            }

            tf->eax = 1;  // ?????????
            break;
        }
        case SYS_USB_MOUSE_INFO: {
            // SYS_USB_MOUSE_INFO (76): ?????? USB ??????????????????
            // ??????: ebx=ep??????, ecx=maxpkt??????, edx=interval??????
            extern uint8_t g_usb_mouse_ep;
            extern uint8_t g_usb_mouse_maxpkt;
            extern uint8_t g_usb_mouse_interval;
            extern uint32_t g_td_ctrl;
            extern uint8_t g_dma_bytes[8];
            extern int g_usb_setproto_result;
            if (tf->ebx == 1) {
                uint32_t d = g_dma_bytes[0]|(g_dma_bytes[1]<<8)|(g_dma_bytes[2]<<16)|(g_dma_bytes[3]<<24);
                tf->eax = (int)d;
            } else if (tf->ebx == 3) {
                extern uint32_t g_ehci_fl_phys;
                tf->eax = (int)g_ehci_fl_phys;
            } else if (tf->ebx == 4) {
                extern uint32_t g_ehci_qh_phys;
                tf->eax = (int)g_ehci_qh_phys;
            } else if (tf->ebx == 2) {
                // Return DMA bytes 4-7
                uint32_t d = g_dma_bytes[4]|(g_dma_bytes[5]<<8)|(g_dma_bytes[6]<<16)|(g_dma_bytes[7]<<24);
                tf->eax = (int)d;
            } else {
                // ebx=0: return packed USB info
                uint32_t info = g_usb_mouse_ep | (g_usb_mouse_maxpkt<<8) | (g_usb_mouse_interval<<16) | ((g_usb_setproto_result & 0xFF) << 24);
                tf->eax = (int)info;
            }
            break;
        }
        case 77: {
            // SYS_KLOG_READ: ecx=0???read klog, ecx=1???read ehci, ecx=2???draw to FB
            extern void klog_read(char *buf, int max);
            /* A full page keeps this temporary buffer on the reclaimable
             * buddy-backed kmalloc path instead of the early allocation pool. */
            char *buf = (char *)kmalloc(4096);
            if (!buf) {
                tf->eax = -1;
                break;
            }
            if (tf->ecx == 2) {
                // Draw klog to framebuffer line by line (kernel space, safe)
                klog_read(buf, 2048);
                volatile uint32_t *fb = (volatile uint32_t *)0xF0000000;
                extern uint16_t vbe_get_pitch(void);
                int pitch = vbe_get_pitch();
                int ppitch = pitch / 4;  // pitch is bytes, ppitch is pixels per row
                int start_y = 0;
                // Clear top half
                for (int dy = 0; dy < 420; dy++)
                    for (int dx = 0; dx < 1024; dx++)
                        fb[(start_y+dy)*ppitch + dx] = 0x00000000;
                // Display lines from bottom of klog (show last ~40 lines)
                int line_y = start_y;
                int pos = 0;
                while (buf[pos] && line_y < 400) {
                    // Find end of line
                    int end = pos;
                    while (buf[end] && buf[end] != '\n' && buf[end] != '\r') end++;
                    // Draw this line
                    for (int i = 0; i < (end-pos) && i < 120; i++) {
                        char ch = buf[pos+i];
                        if (ch < 32 || ch > 126) ch = ' ';
                        const unsigned char *g = font8x8_data[(unsigned char)ch - 32];
                        for (int r = 0; r < 8; r++) {
                            unsigned char bits = g[r];
                            for (int c = 0; c < 8; c++)
                                if (bits & (0x80 >> c))
                                    fb[(line_y+r)*ppitch + 2 + i*8 + c] = 0x0000FF00;
                        }
                    }
                    line_y += 10;
                    // Skip to next line
                    pos = end;
                    while (buf[pos] == '\n' || buf[pos] == '\r') pos++;
                }
                tf->eax = 0;
            } else if (tf->ecx == 1) {
                extern char *g_ehci_debug_buf;
                extern int g_ehci_debug_len;
                int len = g_ehci_debug_len;
                if (len > 2047) len = 2047;
                if (g_ehci_debug_buf && len > 0) {
                    memcpy(buf, g_ehci_debug_buf, len);
                    buf[len] = 0;
                } else {
                    buf[0] = 0;
                }
                copy_to_user((void*)tf->ebx, buf, 2048);
                tf->eax = 0;
            } else {
                klog_read(buf, 2048);
                copy_to_user((void*)tf->ebx, buf, 2048);
                tf->eax = 0;
            }
            kfree(buf);
            break;
        }
        case SYS_NET_BIND: {
            uint32_t requested_port = tf->ebx;
            if (requested_port > 65535u) {
                printf("[net] UDP bind failed: invalid port %u\n", requested_port);
                tf->eax = -1;
                break;
            }

            extern int net_get_device_count(void);
            extern net_device_t **net_get_all_devices(void);
            int count = net_get_device_count();
            net_device_t **devices = net_get_all_devices();
            net_device_t *usable = NULL;
            for (int i = 0; devices && i < count; ++i) {
                net_device_t *candidate = devices[i];
                if (!candidate || !candidate->send || candidate->ip_addr == 0 ||
                    strcmp(candidate->name, "lo") == 0)
                    continue;
                if (current_net_device[0] &&
                    strcmp(candidate->name, current_net_device) != 0)
                    continue;
                usable = candidate;
                break;
            }
            if (!usable) {
                printf("[net] UDP bind failed: no initialized network interface\n");
                tf->eax = -1;
                break;
            }

            extern void net_bind_udp_port(uint16_t port);
            net_bind_udp_port((uint16_t)requested_port);
            printf("[net] UDP bind ready: device=%s port=%u\n",
                   usable->name, requested_port);
            tf->eax = 0;
            break;
        }
        case SYS_NET_RECV_UDP: {
            // SYS_NET_RECV_UDP (53): ?????? UDP ??????
            // ??????: ebx = ??????????????? ecx = ????????????
            // ??????: eax = ????????????????????? -1 ????????? -2 ??????

            extern int net_recv_udp_internal(char *buf, int len, int *port);

            char *user_buf = (char *)tf->ebx;
            int max_len = (int)tf->ecx;
            int temp_port = 0;

            // ?????????????????????
            if (max_len <= 0 || max_len > UDP_RX_BUF_SIZE) {
                tf->eax = -2;
                break;
            }
            uint32_t temp_alloc_size = (max_len < 4096) ? 4096 : (uint32_t)max_len;
            char *temp_buf = (char *)kmalloc(temp_alloc_size);
            if (!temp_buf) {
                tf->eax = -2;
                break;
            }

            int ret = net_recv_udp_internal(temp_buf, max_len, &temp_port);

            if (ret <= 0) {
                kfree(temp_buf);
                tf->eax = ret;
                break;
            }

            // ???????????????????????????
            if (copy_to_user(user_buf, temp_buf, ret) != 0) {
                kfree(temp_buf);
                tf->eax = -2;
                break;
            }

            kfree(temp_buf);
            tf->eax = ret;
            break;
        }
        case 78: { /* SYS_CHERRYUSB_MOUSE_READ ???removed, use SYS_USB_MOUSE_POLL instead */
            tf->eax = -1;
            break;
        }
        case SYS_LS_DISK: {
            /* arg1 = user buf, arg2 = max, arg3 = path string */
            char *kbuf = (char *)kmalloc(4096);
            char kpath[128];
            int outmax = arg2;
            int ret = -1;
            if (!kbuf) {
                tf->eax = -1;
                break;
            }
            if (outmax <= 0 || outmax > 4096) outmax = 4096;
            kbuf[0] = '\0';
            const char *path = "/";
            if (arg3) {
                copy_from_user(kpath, (const char*)arg3, sizeof(kpath) - 1);
                kpath[sizeof(kpath) - 1] = '\0';
                path = kpath;
            }
            /* FAT32 probing performs synchronous USB block transfers.  Run it
             * only for an explicit /usb access, never from the scheduler idle
             * hook where it would stop mouse callbacks and WiFi RX progress. */
            if (path[0] == '/' && path[1] == 'u' && path[2] == 's' &&
                path[3] == 'b' && (path[4] == 0 || path[4] == '/')) {
                extern int vfs_mount_active(const char *mount_path);
                extern int xhci_wait_for_msc_mount(unsigned int timeout_ms);
                /* Do one bounded progress step only.  A GUI command must not
                 * spend seconds spinning inside the kernel when no disk is
                 * attached or a controller is not responding. */
                if (!vfs_mount_active("/usb"))
                    (void)xhci_wait_for_msc_mount(1);
                if (!vfs_mount_active("/usb")) {
                    const char *pending = "USB mount failed or device not ready.\n";
                    int p = 0;
                    while (pending[p] && p < outmax - 1) {
                        kbuf[p] = pending[p];
                        p++;
                    }
                    kbuf[p] = '\0';
                    if (arg1) copy_to_user((void*)arg1, kbuf, outmax);
                    kfree(kbuf);
                    tf->eax = p;
                    break;
                }
            }
            extern int vfs_list_dir(const char *path, char *buf, int max);
            ret = vfs_list_dir(path, kbuf, outmax);
            printf("[lsdisk] path='%s' ret=%d first='%c'\n",
                   path, ret, kbuf[0] ? kbuf[0] : '.');
            if (ret < 0) {
                int p = 0;
                const char *s = "ls: cannot access ";
                while (s[p] && p < outmax - 1) { kbuf[p] = s[p]; p++; }
                for (int i = 0; path[i] && p < outmax - 1; i++) kbuf[p++] = path[i];
                if (p < outmax - 1) kbuf[p++] = '\n';
                kbuf[p] = '\0';
            } else {
                if (ret >= outmax) ret = outmax - 1;
                kbuf[ret] = '\0';
            }
            if(arg1) copy_to_user((void*)arg1, kbuf, outmax);
            kfree(kbuf);
            tf->eax = ret;
            break;
        }
        case 80: { /* SYS_NETLOG: netlog <ip> <port> ???send console via UDP */
            uint32_t ebx = tf->ebx;
            uint32_t ecx = tf->ecx;
            printf("[netlog] ebx=0x%x ecx=%d\n", ebx, ecx);
            if (ebx == 0) {
                printf("[netlog] disabled\n");
                tf->eax = 0;
                break;
            }
            /* Parse IP */
            const char *ip_str = (const char *)ebx;
            printf("[netlog] ip_str='%s'\n", ip_str);
            int port = (int)ecx;
            if (port <= 0 || port > 65535) port = 9999;
            uint32_t dst_ip = 0;
            uint8_t octets[4]; int oi = 0; uint32_t cur = 0;
            const char *p = ip_str; while (*p == ' ') p++;
            for (; *p; p++) {
                if (*p == '.') { octets[oi++] = (uint8_t)cur; cur = 0; }
                else if (*p >= '0' && *p <= '9') cur = cur * 10 + (*p - '0');
                else if (*p == ' ') break;
            }
            octets[oi] = (uint8_t)cur;
            dst_ip = (octets[0] << 24) | (octets[1] << 16) | (octets[2] << 8) | octets[3];
            printf("[netlog] dst=%d.%d.%d.%d:%d\n", octets[0], octets[1], octets[2], octets[3], port);

            /* Get console data */
            extern void *console_get_buf(void);
            extern int  console_get_len(void);
            char *data = (char *)console_get_buf();
            int len = console_get_len();
            printf("[netlog] console buf=%p len=%d first=%02x%02x%02x\n",
                   data, len, data?data[0]:0, data?data[1]:0, data?data[2]:0);
            if (!data || len <= 0) { printf("[netlog] console empty\n"); tf->eax = -1; break; }

            /* Get device ???copy case 45 */
            extern int net_get_device_count(void);
            extern net_device_t **net_get_all_devices(void);
            int cnt = net_get_device_count();
            net_device_t **devs = net_get_all_devices();
            printf("[netlog] net devs=%d\n", cnt);
            net_device_t *dev = NULL;
            for (int i = 0; i < cnt; i++)
                if (devs[i] && devs[i]->send && strcmp(devs[i]->name, "lo") != 0)
                    { dev = devs[i]; printf("[netlog] picked %s\n", dev->name); break; }
            if (!dev) { printf("[netlog] no device\n"); tf->eax = -2; break; }

            /* Send */
            extern int udp_output(net_device_t *d, uint32_t ip,
                                  uint16_t sp, uint16_t dp, uint8_t *b, uint32_t l);
            printf("[netlog] calling udp_output dev=%s dst=0x%x port=%d len=%d data=%p\n",
                   dev->name, dst_ip, port, len, data);
            int ret = udp_output(dev, dst_ip, port, port, (uint8_t *)data, len);
            printf("[netlog] udp_output returned %d\n", ret);
            tf->eax = (ret >= 0) ? 0 : -4;
            break;
        }
        case 81: { /* klog.flush */
            extern int klog_flush(void);
            tf->eax = klog_flush();
            break;
        }
        case 82: { /* SYS_GET_USB_LOG ???filter by keyword in edx, or all if empty */
            char *ubuf = (char *)tf->ebx;
            int   maxlen = (int)tf->ecx;
            const char *kw = (const char *)tf->edx; /* filter keyword, "" or NULL = all */
            int kwlen = 0; if(kw) while(kw[kwlen]) kwlen++;
            extern void usb_log_snapshot(void);
            extern void *usb_log_get_buf(void);
            extern int   usb_log_get_size(void);
            usb_log_snapshot();
            char *kbuf = (char *)usb_log_get_buf();
            int   klen = usb_log_get_size();
            if (!ubuf || maxlen <= 0) { tf->eax = -1; break; }
            if (!kbuf || klen <= 0) { tf->eax = 0; break; }

            /* An unfiltered request is a console view: return the newest
             * complete lines, rather than filling the caller buffer with the
             * oldest part of the circular log snapshot. */
            if (kwlen == 0) {
                int start = klen - (maxlen - 1);
                if (start < 0) start = 0;
                while (start > 0 && start < klen && kbuf[start - 1] != '\n')
                    start++;
                int out = 0;
                for (int i = start; i < klen && out < maxlen - 1; i++)
                    ubuf[out++] = kbuf[i];
                ubuf[out] = 0;
                tf->eax = out;
                break;
            }

            int out = 0, ls = 0;
            for (int i = 0; i < klen && out < maxlen - 1; i++) {
                if (kbuf[i] != '\n' && i < klen - 1) continue;
                int ok = 0;
                if (!ok) {
                    for (int j = ls; j <= i - kwlen; j++) {
                        int m = 1;
                        for (int k = 0; k < kwlen; k++)
                            if (kbuf[j+k] != kw[k]) { m=0; break; }
                        if (m) { ok = 1; break; }
                    }
                }
                if (ok) {
                    for (int j = ls; j <= i && out < maxlen - 1; j++)
                        ubuf[out++] = kbuf[j];
                }
                ls = i + 1;
            }
            ubuf[out] = 0;
            tf->eax = out;
            break;
        }
        case SYS_WIFI_CONNECT_LOG:
            tf->eax = rtl8188eu_wifi_set_connect_log((int)arg1);
            break;
        case SYS_USB_LOG_PAGE: {
            char *ubuf = (char *)tf->ebx;
            int maxlen = (int)tf->ecx;
            int offset = (int)tf->edx;
            extern void usb_log_snapshot(void);
            extern void *usb_log_get_buf(void);
            extern int usb_log_get_size(void);
            if (!ubuf || maxlen <= 1 || offset < 0) {
                tf->eax = -1;
                break;
            }
            /* Freeze the ring snapshot on the first page; later page reads
             * continue through that same oldest-to-newest byte sequence. */
            if (offset == 0)
                usb_log_snapshot();
            char *kbuf = (char *)usb_log_get_buf();
            int klen = usb_log_get_size();
            if (!kbuf || offset >= klen) {
                ubuf[0] = 0;
                tf->eax = 0;
                break;
            }
            int out = 0;
            while (offset < klen && out < maxlen - 1)
                ubuf[out++] = kbuf[offset++];
            ubuf[out] = 0;
            tf->eax = out;
            break;
        }
        case SYS_USB_INIT: {
            extern int usb_get_init_state(void);
            tf->eax = usb_get_init_state();
            printf("[syscall] USB init syscall is status-only, state=%d\n", tf->eax);
            break;
        }
        case SYS_USB_LOG_SAVE: {
            extern int fat32_save_log(void);
            extern int vfs_mount_active(const char *mount_path);
            extern int xhci_wait_for_msc_mount(unsigned int timeout_ms);
            extern int usb_printk(const char *fmt, ...);
            usb_printk("usb log save: request received\n");
            if (!vfs_mount_active("/usb"))
                (void)xhci_wait_for_msc_mount(3000);
            if (!vfs_mount_active("/usb")) {
                tf->eax = -1;
                usb_printk("usb log save: /usb not mounted after wait\n");
                printf("[syscall] USB log save failed: /usb not mounted\n");
                break;
            }
            usb_printk("usb log save: /usb mounted; entering FAT32 save\n");
            tf->eax = fat32_save_log();
            printf("[syscall] USB log save %s\n",
                   tf->eax == 0 ? "OK" : "failed");
            {
                extern int usb_printk(const char *fmt, ...);
                usb_printk("usb log save result=%d mount=%d\n",
                           tf->eax, vfs_mount_active("/usb"));
            }
            break;
        }
        case SYS_NET_IFINFO: {
            struct net_ifinfo {
                char name[16];
                uint8_t mac[6];
                uint16_t mtu;
                uint32_t ip;
                uint32_t netmask;
                uint32_t gateway;
                uint32_t flags;
            };
            struct net_ifinfo snapshot[16];
            struct net_ifinfo *user_info = (struct net_ifinfo *)arg1;
            uint32_t capacity = arg2;
            int count = net_get_device_count();
            net_device_t **devices = net_get_all_devices();
            if (!user_info || capacity == 0) {
                tf->eax = -1;
                break;
            }
            if (capacity > 16u) capacity = 16u;
            if (count > (int)capacity) count = (int)capacity;
            memset(snapshot, 0, sizeof(snapshot));
            for (int i = 0; i < count; ++i) {
                net_device_t *dev = devices[i];
                if (!dev) continue;
                strncpy(snapshot[i].name, dev->name,
                        sizeof(snapshot[i].name) - 1);
                memcpy(snapshot[i].mac, dev->mac_addr, sizeof(snapshot[i].mac));
                snapshot[i].mtu = dev->mtu;
                snapshot[i].ip = dev->ip_addr;
                snapshot[i].netmask = dev->netmask;
                snapshot[i].gateway = dev->gateway;
                if (dev->send) snapshot[i].flags |= 1u;
                /* The loopback device must never inherit the active
                 * Ethernet/Wi-Fi address supplied by net_device_register().
                 * Normalize it here as the syscall is the ABI consumed by
                 * ifconfig/net.if and is independent of init ordering. */
                if (strcmp(dev->name, "lo") == 0) {
                    snapshot[i].ip = 0x7F000001u;
                    snapshot[i].netmask = 0xFF000000u;
                    snapshot[i].gateway = 0;
                    snapshot[i].mtu = 65535u;
                    snapshot[i].flags |= 4u;
                }
                if (current_net_device[0] != '\0' &&
                    strcmp(dev->name, current_net_device) == 0)
                    snapshot[i].flags |= 2u;
                if (strcmp(dev->name, "wlan1") == 0 &&
                    aic8800dc_connection_status() == 8)
                    snapshot[i].flags |= 4u;
                if (strcmp(dev->name, "wlan0") == 0 &&
                    rtl8188eu_wifi_status() == 8)
                    snapshot[i].flags |= 4u;
            }
            if (copy_to_user(user_info, snapshot,
                             (uint32_t)count * sizeof(snapshot[0])) != 0) {
                tf->eax = -1;
                break;
            }
            tf->eax = count;
            break;
        }
        case SYS_AI_LOG_APPEND: {
            const char *user_text = (const char *)arg1;
            uint32_t length = arg2;
            if (!user_text || length == 0 || length > 512) {
                tf->eax = -1;
                break;
            }
            char text[512];
            if (copy_from_user(text, user_text, length) != 0) {
                tf->eax = -1;
                break;
            }
            extern void ai_log_write(const char *, int);
            ai_log_write(text, (int)length);
            tf->eax = (int)length;
            break;
        }
        case SYS_AI_LOG_SAVE: {
            extern int fat32_save_ai_log(void);
            extern int vfs_mount_active(const char *mount_path);
            extern int xhci_wait_for_msc_mount(unsigned int timeout_ms);
            if (!vfs_mount_active("/usb"))
                (void)xhci_wait_for_msc_mount(3000);
            if (!vfs_mount_active("/usb")) {
                tf->eax = -1;
                break;
            }
            tf->eax = fat32_save_ai_log();
            printf("[syscall] AI log save %s to /usb/AI.log\n",
                   tf->eax == 0 ? "OK" : "failed");
            break;
        }
        case SYS_AI_LOG_READ: {
            char *user_buf = (char *)arg1;
            uint32_t capacity = arg2;
            if (!user_buf || capacity < 2 || capacity > 16384) {
                tf->eax = -1;
                break;
            }
            extern void ai_log_snapshot(void);
            extern void *ai_log_get_buf(void);
            extern int ai_log_get_size(void);
            ai_log_snapshot();
            char *snapshot = (char *)ai_log_get_buf();
            int size = ai_log_get_size();
            if (!snapshot || size < 0) {
                tf->eax = -1;
                break;
            }
            uint32_t count = (uint32_t)size;
            if (count > capacity - 1) count = capacity - 1;
            if (copy_to_user(user_buf, snapshot + (size - (int)count), count) != 0 ||
                copy_to_user(user_buf + count, "\0", 1) != 0) {
                tf->eax = -1;
                break;
            }
            tf->eax = (int)count;
            break;
        }
        case SYS_REBOOT: {
            uint32_t flags;
            printf("[power] reboot requested\n");
            __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
            unsigned int wait;
            for (wait = 0; wait < 1000000; ++wait) {
                if (!(inb(0x64) & 0x02)) break;
                __asm__ volatile("pause");
            }
            if (wait < 1000000) outb(0x64, 0xFE);
            for (wait = 0; wait < 1000000; ++wait)
                __asm__ volatile("pause");
            /* Common PC chipset full-reset control, used if 8042 reset failed. */
            outb(0xCF9, 0x02);
            outb(0xCF9, 0x06);
            for (wait = 0; wait < 1000000; ++wait)
                __asm__ volatile("pause");
            __asm__ volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
            tf->eax = -1;
            break;
        }
        case SYS_USB_STATUS: {
            extern int usb_get_init_state(void);
            tf->eax = usb_get_init_state();
            break;
        }
        case SYS_USB_LOG_DISPLAY: {
            extern void usb_log_set_console(int enabled);
            extern int usb_log_get_console(void);
            if ((int)tf->ebx >= 0)
                usb_log_set_console(tf->ebx ? 1 : 0);
            tf->eax = usb_log_get_console();
            break;
        }
        default:
            //   printf ES
            // printf("[syscall] unknown num=%d\n", num);
            tf->eax = -1;
            break;
    }

    // CR3!
    // CR3,
    // Linux 0.11CR3
}

// ==================== ???????????????????????? ====================

/**
 * @brief syscall_net_ifconfig() - ????????????????????????
 */
int syscall_net_ifconfig(void) {
    int ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_NET_IFCONFIG)
        : "memory", "cc"
    );
    return ret;
}

/**
 * @brief syscall_lspci() - ????????????PCI ??????
 */
int syscall_lspci(void) {
    int ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_LSPCI)
        : "memory", "cc"
    );
    return ret;
}

/**
 * @brief net_send_udp() - ??????UDP ???
 */
int net_send_udp(const char *ip, int port, const char *data, int len) {
    int ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_NET_SEND_UDP), "b"(ip), "c"(port), "d"(data), "S"(len)
        : "memory", "cc"
    );
    return ret;
}


