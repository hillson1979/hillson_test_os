#include "types.h"
#include "task.h"
#include "tty.h"
#include "lapic.h"
#include "kmalloc.h"
#include "fs/fat32.h"
#include "string.h"

struct tty_output_queue {
    volatile uint32_t lock;
    uint32_t head;
    uint32_t count;
    char data[TTY_OUTPUT_CAPACITY];
    uint32_t log_head;
    uint32_t log_count;
    char log_data[TTY_LOG_CAPACITY];
};

static struct tty_output_queue tty_queues[TTY_MAX_COUNT];
static volatile uint32_t tty_alloc_lock;
static volatile uint32_t tty_count;

static uint32_t lock_acquire(volatile uint32_t *lock)
{
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory", "cc");
    uint32_t one = 1;
    do {
        __asm__ volatile("xchgl %0, %1" : "+r"(one), "+m"(*lock) :: "memory");
        if (one == 0) return flags;
        one = 1;
    } while (1);
}

static void lock_release(volatile uint32_t *lock, uint32_t flags)
{
    __asm__ volatile("movl $0, %0" : "=m"(*lock) :: "memory");
    __asm__ volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
}

int tty_create_for_current(void)
{
    extern struct task_t *current_task[4];
    struct task_t *task = current_task[logical_cpu_id()];
    if (!task) return -1;
    uint32_t flags = lock_acquire(&tty_alloc_lock);
    if (tty_count >= TTY_MAX_COUNT) {
        lock_release(&tty_alloc_lock, flags);
        return -1;
    }
    int id = (int)tty_count++;
    task->tty_id = id;
    lock_release(&tty_alloc_lock, flags);
    return id;
}

int tty_bind_current(int tty_id)
{
    extern struct task_t *current_task[4];
    struct task_t *task = current_task[logical_cpu_id()];
    if (!task || tty_id < 0 || tty_id >= (int)tty_count) return -1;
    task->tty_id = tty_id;
    return 0;
}

int tty_inherit(struct task_t *child, const struct task_t *parent)
{
    if (!child || !parent) return -1;
    child->tty_id = parent->tty_id;
    return 0;
}

int tty_write_current(const char *data, uint32_t length)
{
    extern struct task_t *current_task[4];
    struct task_t *task = current_task[logical_cpu_id()];
    if (!task || task->tty_id < 0 || task->tty_id >= (int)tty_count || !data) return -1;
    struct tty_output_queue *q = &tty_queues[task->tty_id];
    uint32_t flags = lock_acquire(&q->lock);
    for (uint32_t i = 0; i < length; ++i) {
        if (q->count == TTY_OUTPUT_CAPACITY) {
            q->head = (q->head + 1) % TTY_OUTPUT_CAPACITY;
            q->count--;
        }
        uint32_t tail = (q->head + q->count) % TTY_OUTPUT_CAPACITY;
        q->data[tail] = data[i];
        q->count++;

        if (q->log_count == TTY_LOG_CAPACITY) {
            q->log_head = (q->log_head + 1) % TTY_LOG_CAPACITY;
            q->log_count--;
        }
        uint32_t log_tail = (q->log_head + q->log_count) % TTY_LOG_CAPACITY;
        q->log_data[log_tail] = data[i];
        q->log_count++;
    }
    lock_release(&q->lock, flags);
    return (int)length;
}

/* Persist the current terminal's child stdout/stderr transcript.  Snapshot
 * under the TTY lock, then release it before FAT32 I/O can block. */
int tty_save_log_current(void)
{
    extern struct task_t *current_task[4];
    struct task_t *task = current_task[logical_cpu_id()];
    if (!task || task->tty_id < 0 || task->tty_id >= (int)tty_count)
        return -1;

    struct tty_output_queue *q = &tty_queues[task->tty_id];
    uint32_t flags = lock_acquire(&q->lock);
    uint32_t len = q->log_count;
    lock_release(&q->lock, flags);
    if (len == 0) return -1;

    /* Never allocate while holding the TTY spinlock/interrupt mask. */
    char *snapshot = (char *)kmalloc(len);
    if (!snapshot) return -1;

    flags = lock_acquire(&q->lock);
    uint32_t copy_len = q->log_count < len ? q->log_count : len;
    uint32_t start = (q->log_head + q->log_count - copy_len) % TTY_LOG_CAPACITY;
    for (uint32_t i = 0; i < copy_len; ++i)
        snapshot[i] = q->log_data[(start + i) % TTY_LOG_CAPACITY];
    lock_release(&q->lock, flags);

    fat32_clear_io_error();
    int ret = fat32_ensure_file("/usb/EXEC.log", copy_len);
    if (ret == 0)
        ret = fat32_overwrite_file("/usb/EXEC.log", snapshot, copy_len);
    kfree(snapshot);
    return ret;
}

int tty_read_output(int tty_id, char *data, uint32_t capacity)
{
    if (tty_id < 0 || tty_id >= (int)tty_count || !data || capacity == 0) return -1;
    struct tty_output_queue *q = &tty_queues[tty_id];
    uint32_t flags = lock_acquire(&q->lock);
    uint32_t n = q->count < capacity ? q->count : capacity;
    for (uint32_t i = 0; i < n; ++i) {
        data[i] = q->data[q->head];
        q->head = (q->head + 1) % TTY_OUTPUT_CAPACITY;
    }
    q->count -= n;
    lock_release(&q->lock, flags);
    return (int)n;
}
