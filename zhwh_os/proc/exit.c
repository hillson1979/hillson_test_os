// proc/exit.c - 进程退出 (do_exit)
// 代码从 syscall.c 移入，行为保持不变。
#include "types.h"
#include "task.h"
#include "interrupt.h"
#include "lapic.h"
#include "printf.h"
#include "fs/fat32.h"

/* spawn JVM 时保存桌面进程的 trapframe，do_exit 时恢复（定义自 syscall.c 移入） */
struct trapframe *saved_desktop_tf = 0;
struct task_t *saved_desktop_task = 0;


void do_exit(int code) {
    extern task_t *current_task[];
    extern int need_resched;
    task_t *task = current_task[logical_cpu_id()];

    if (!task) {
        printf("[do_exit] No current task!\n");
        return;
    }

    printf("[do_exit] Task %d exiting with code %d\n", task->pid, code);

    /* Remove the exiting task from the circular scheduler chain before it
     * becomes invisible (user_stack == 0).  Leaving a terminated node as its
     * own next pointer makes pick_next_task_cfs() spin on it forever and the
     * desktop parent is never scheduled again. */
    task_t *prev_task = task->prev;
    task_t *next_task = task->next;
    if (prev_task && next_task && prev_task != task && next_task != task) {
        prev_task->next = next_task;
        next_task->prev = prev_task;
        /* SYS_EXIT is still unwinding on this task's kernel stack.  Keep
         * current_task unchanged until schedule(), but point the dead node at
         * the surviving successor so pick_next_task_cfs() can leave it. */
        task->prev = prev_task;
        task->next = next_task;
        printf("[do_exit] Unlinked task %d; next runnable pid=%d\n",
               task->pid, next_task->pid);
    } else {
        task->prev = task;
        task->next = task;
        printf("[do_exit] Task %d was the only scheduler node\n", task->pid);
    }

    // 1. 
    task->state = PS_TERMNAT;

    // 2. user_stack ?????????????????????????????????, ????????????
    // (?????? PD ?????????????????????????????????
    task->user_stack = 0;

    // 3. 
    // task->pde 
    if (task->pde != 0 && task->pde != (uint32_t*)0x101000) {
        printf("[do_exit] Freeing user page directory at 0x%x (virt)\n", (uint32_t)task->pde);
        // TODO: 
        // 
        // pmm_free_page 
        //  virt_to_phys 
        printf("[do_exit] TODO: Need virt_to_phys conversion for PDE\n");
        task->pde = 0;
    }

    // 4.  trapframe
    if (task->tf != 0) {
        printf("[do_exit] Trapframe was at 0x%x (will be freed with kstack)\n", (uint32_t)task->tf);
        task->tf = 0;
    }

    // 5.  (kstack) 
    // 
    // 
    printf("[do_exit] Kernel stack at 0x%x (keeping for now)\n", task->kstack);

    // 6. 
    // TODO: 
    printf("[do_exit] Task %d marked as terminated\n", task->pid);

    // 7. spawn ??????????????????, ????????????
    extern struct trapframe *saved_desktop_tf;
    extern struct task_t *saved_desktop_task;
    if (saved_desktop_tf != 0 && saved_desktop_task != 0) {
        /* Persist the foreground AI/session log to the physical USB model disk.
         * Failure is non-fatal: desktop restoration must always continue. */
        extern void *console_get_buf(void);
        extern int console_get_len(void);
        int log_len = console_get_len();
        if (log_len > 65536) log_len = 65536;
        int log_ret = fat32_overwrite_file("/usb/USB.log",
                                           (const char *)console_get_buf(),
                                           (uint32_t)log_len);
        printf("[do_exit] USB AI log save %s (%d bytes)\n",
               log_ret == 0 ? "OK" : "failed", log_len);

        printf("[do_exit] Restoring desktop pid=%d\n", saved_desktop_task->pid);
        struct trapframe *dtf = saved_desktop_tf;
        struct task_t *dtask = saved_desktop_task;
        saved_desktop_tf = 0;
        saved_desktop_task = 0;
        dtask->state = 1; // PS_RUNNING
        dtask->tf = dtf;
        current_task[logical_cpu_id()] = dtask;
        extern void task_to_user_mode_with_task(struct task_t*);
        task_to_user_mode_with_task(dtask);
    }

    // 8.
    need_resched = 1;

    // 9.
    // 
    /* Use the successor captured before unlinking. */
    task_t *next = next_task;
    if (next == task || next->state == PS_TERMNAT || next->state == PS_DESTROY) {
        printf("[do_exit] No more runnable tasks, halting...\n");
        extern void klog_save_to_ramfs(void);
        klog_save_to_ramfs();
        __asm__ volatile("cli");
        while (1) {
            __asm__ volatile("hlt");
        }
    }

    //
    //
}

/* 查询 pid 对应的任务状态（父进程等待子进程退出时轮询用）。
 * 任务链表在 task_load/do_fork 中既有线性链也有环，两个方向都走，
 * 并加迭代上限，防止环导致死循环。返回 state，找不到返回 -1。 */
int do_task_state(pid_t pid) {
    extern task_t *current_task[];
    task_t *start = current_task[0];
    task_t *t = start;
    int cap = 512;
    while (t && cap-- > 0) {
        if (t->pid == pid) return t->state;
        t = t->next;
        if (t == start) break;
    }
    t = start;
    cap = 512;
    while (t && cap-- > 0) {
        if (t->pid == pid) return t->state;
        t = t->prev;
        if (t == start) break;
    }
    return -1;
}

/* Cooperative cancellation: the child exits at its next SYS_YIELD, avoiding
 * unsafe teardown while it is executing inside a kernel syscall. */
int do_task_cancel(pid_t pid) {
    extern task_t *current_task[];
    task_t *caller = current_task[logical_cpu_id()];
    task_t *start = current_task[0];
    task_t *t = start;
    int cap = 512;
    while (t && cap-- > 0) {
        if (t->pid == pid) {
            if (!caller || t->ppid != caller->pid) return -1;
            if (t->state == PS_TERMNAT || t->state == PS_DESTROY) return -2;
            t->pending_signals |= (1u << 14); /* SIGTERM */
            t->has_signal = 1;
            return 0;
        }
        t = t->next;
        if (t == start) break;
    }
    return -1;
}
