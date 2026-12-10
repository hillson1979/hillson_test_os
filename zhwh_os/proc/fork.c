// proc/fork.c - fork 系统调用实现 (do_fork)
// 代码从 task.c 移入，行为保持不变。
#include "types.h"
#include "task.h"
#include "interrupt.h"
#include "lapic.h"
#include "mm.h"
#include "highmem_mapping.h"
#include "string.h"
#include "printf.h"

/* 以下全局变量定义在 task.c 中 */
extern task_t* current_task[];
extern task_t* task_list[];
extern uint32_t nextid;
extern uint32_t task_count;
extern uint32_t task_total_count;

/* PID 0 belongs to the idle task.  Do not trust nextid blindly: early boot
 * task creation and the fork path both allocate IDs, and a stale/corrupt
 * counter must not make fork() return 0 to its parent (which would make the
 * parent mistake itself for the child and exec over the desktop). */
static pid_t alloc_fork_pid(void)
{
    uint32_t candidate = nextid;
    struct task_t *head = current_task[logical_cpu_id()];

    for (uint32_t tries = 0; tries < 65536; ++tries) {
        if (candidate == 0) candidate = 1;
        int used = 0;
        struct task_t *t = head;
        for (uint32_t n = 0; t && n < 512; ++n) {
            if (t->pid == candidate) {
                used = 1;
                break;
            }
            t = t->next;
            if (t == head) break;
        }
        if (!used) {
            nextid = candidate + 1;
            if (nextid == 0) nextid = 1;
            return candidate;
        }
        ++candidate;
    }
    return 0;
}

static int page_in_stack_allocation(uint32_t page, uint32_t stack_phys)
{
    return stack_phys && page >= stack_phys &&
           page < stack_phys + KSTACK_SIZE;
}

/* Free unpublished fork allocations without double-freeing overlaps. */
static void free_unique_pages(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t pages[3] = { a, c, d };
    if (b) pmm_free_pages(b, KSTACK_SIZE / PAGE_SIZE);
    for (uint32_t i = 0; i < 3; ++i) {
        if (!pages[i] || page_in_stack_allocation(pages[i], b)) continue;
        int duplicate = 0;
        for (uint32_t j = 0; j < i; ++j)
            if (pages[j] == pages[i]) duplicate = 1;
        if (!duplicate) pmm_free_page(pages[i]);
    }
}


/*
//call this function in driver program later
void task_register_idle(task_idle_timer_t handler, uint32_t type)
{
	printf("Register idler: %d\n", type);
        int IDLE_FOREGROUND=0;
	idle_timer_t* newidle = kmalloc(sizeof(idle_timer_t));
	if (!newidle) {
		return;
	}
	newidle->func = handler;
	if (type == IDLE_FOREGROUND) {
		newidle->next = task_idles;
		task_idles = newidle;
	} else {
		newidle->next = timer_idles;
		timer_idles = newidle;
	}
}

/*
 * do_fork() - fork 系统调用的实现
 * 创建当前进程的副本，包括独立的地址空间
 *
 * 返回值：
 * - 在父进程中：返回子进程的 task_t 指针
 * - 在子进程中：返回 NULL (通过设置 tf->eax = 0)
 *
 * 参考：
 * - Linux 0.11 do_fork()
 * - xv6 fork()
 * - OSDev wiki "Process Forking"
 */
task_t* do_fork(void) {
    extern task_t *current_task[];
    task_t *parent = current_task[logical_cpu_id()];

    if (!parent) {
        printf("[do_fork] ERROR: No current task!\n");
        return NULL;
    }

    printf("[do_fork] Parent PID=%d forking...\n", parent->pid);
    printf("[do_fork] parent=0x%x, parent->tf=0x%x, parent->kstack=0x%x\n",
           (uint32_t)parent, (uint32_t)parent->tf, (uint32_t)parent->kstack);

    // ⚠️ 安全检查：确保 parent->tf 有效
    if (parent->tf == NULL) {
        printf("[do_fork] ERROR: parent->tf is NULL!\n");
        return NULL;
    }

    // ⚠️ 获取内核的 CR3（需要用来映射子进程的内存到内核页表）
    extern void map_page(uint32_t pde_phys, uint32_t vaddr, uint32_t paddr, uint32_t flags);
    extern uint32_t kernel_page_directory_phys;  // ⚠️ 使用全局变量，不是当前CR3

    // 1. 分配新任务结构
    uint32_t child_phys = pmm_alloc_page();
    if (!child_phys) {
        printf("[do_fork] ERROR: Failed to allocate task structure!\n");
        return NULL;
    }
    uint32_t child_virt = phys_to_virt(child_phys);

    // ⚠️⚠️⚠️ 关键修复：临时切换到内核 CR3 来执行映射操作
    // 原因：当前在系统调用中，CR3 是父进程的 CR3，需要切换到内核 CR3 才能修改内核页目录
    uint32_t current_cr3;
    __asm__ volatile("movl %%cr3, %0" : "=r"(current_cr3));
    uint32_t kernel_cr3_value = kernel_page_directory_phys | 0x3;  // 添加标志位
    __asm__ volatile("movl %0, %%cr3" : : "r"(kernel_cr3_value));
    printf("[do_fork] Temporarily switched CR3: 0x%x -> 0x%x\n", current_cr3, kernel_cr3_value);

    // ⚠️⚠️⚠️ 关键修复：将子进程任务结构映射到内核的页表中
    // 原因：child_phys 可能在 16MB 之前，不在内核的直接映射区域
    printf("[do_fork] Mapping child task struct to kernel page table: phys=0x%x, virt=0x%x\n",
           child_phys, child_virt);
    map_page(kernel_page_directory_phys, child_virt, child_phys, PAGE_PRESENT | PAGE_WRITABLE);
    printf("[do_fork] Child task struct mapped\n");

    task_t *child = (task_t*)child_virt;
    memset(child, 0, PAGE_SIZE);

    // 2. 复制任务结构的基本字段
    child->pid = alloc_fork_pid();
    if (child->pid == 0) {
        printf("[do_fork] ERROR: PID space exhausted\n");
        pmm_free_page(child_phys);
        __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
        return NULL;
    }
    printf("[do_fork] allocated nonzero PID=%u (nextid=%u)\n",
           child->pid, nextid);
    child->ppid = parent->pid;
    child->tty_id = parent->tty_id;
    child->uid = parent->uid;
    child->gid = parent->gid;
    child->state = PS_CREATED;
    child->cpu = parent->cpu;
    child->nice = parent->nice;
    child->has_run_user = 0;  // ⚠️⚠️⚠️ 子进程还未进入过用户态
    child->start_time = 0;  // 将在调度时设置
    child->time_slice = parent->time_slice;
    child->vruntime = 0;
    child->load_weight = parent->load_weight;
    child->directory = parent->directory;
    child->name = parent->name;
    child->size = parent->size;
    child->entry = parent->entry;
    child->signal_handler = parent->signal_handler;
    child->signal_mask = parent->signal_mask;
    child->pending_signals = 0;
    // ⚠️ intr_depth 字段已删除
    child->has_signal = false;
    child->idle_flags = 0;

    // ⚠️⚠️⚠️ 关键修复：复制 user_stack 字段!
    // 子进程和父进程共享同一个用户虚拟地址空间(COW),所以 user_stack 值相同
    child->user_stack = parent->user_stack;

    // 3. 分配独立的内核栈
    uint32_t kstack_phys = pmm_alloc_pages(KSTACK_SIZE / PAGE_SIZE);
    if (!kstack_phys) {
        printf("[do_fork] ERROR: Failed to allocate kernel stack!\n");
        // 释放任务结构
        pmm_free_page(child_phys);
        return NULL;
    }
    if (page_in_stack_allocation(child_phys, kstack_phys)) {
        printf("[do_fork] FATAL: allocator returned task page again for kstack: 0x%x\n",
               kstack_phys);
        free_unique_pages(child_phys, kstack_phys, 0, 0);
        __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
        return NULL;
    }
    uint32_t kstack_virt = phys_to_virt(kstack_phys);
    child->kstack = (uint32_t*)kstack_virt;
    child->esp0 = kstack_virt + KSTACK_SIZE;
    child->esp = kstack_virt + KSTACK_SIZE;

    printf("[do_fork] Child task struct virt=0x%x, kstack_phys=0x%x, kstack_virt=0x%x, esp=0x%x\n",
           (uint32_t)child, kstack_phys, kstack_virt, child->esp);

    // ⚠️⚠️⚠️ 关键修复：将子进程的内核栈映射到内核的页表中
    // 原因：内核执行时使用内核的 CR3，需要能访问子进程的内核栈
    // kstack_phys 可能在 16MB 之前（不在内核的直接映射区域）
    printf("[do_fork] Mapping child kstack to kernel page table: phys=0x%x, virt=0x%x\n",
           kstack_phys, kstack_virt);
    for (uint32_t off = 0; off < KSTACK_SIZE; off += PAGE_SIZE)
        map_page(kernel_page_directory_phys, kstack_virt + off,
                 kstack_phys + off, PAGE_PRESENT | PAGE_WRITABLE);
    printf("[do_fork] Child kernel stack mapped to kernel page table\n");

    // ⚠️⚠️⚠️ 标准 fork 实现：每个子进程有独立的 CR3（页目录）
    //
    // 设计原则：
    //   1. 子进程有独立的页目录（自己的 CR3）
    //   2. 内核空间映射（768-1023）直接复制（所有进程共享）
    //   3. 用户空间映射（0-767）需要复制页表和物理页（COW）
    //
    // 为什么要独立 CR3？
    // fork: 共享 CR3，execv 会创建新映射
    extern uint32_t kernel_page_directory_phys;
    /* fork must not leave parent and child on the same CR3.  Clone the
     * page-directory and user page tables; user pages use the existing COW
     * fault path, while the supervisor half remains shared. */
    uint32_t child_pd_phys = pmm_alloc_page();
    if (!child_pd_phys) {
        printf("[do_fork] ERROR: cannot allocate child page directory\n");
        free_unique_pages(child_phys, kstack_phys, 0, 0);
        __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
        return NULL;
    }
    if (child_pd_phys == child_phys ||
        page_in_stack_allocation(child_pd_phys, kstack_phys)) {
        printf("[do_fork] FATAL: overlapping allocation: task=0x%x kstack=0x%x child_pd=0x%x\n",
               child_phys, kstack_phys, child_pd_phys);
        free_unique_pages(child_phys, kstack_phys, child_pd_phys, 0);
        __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
        return NULL;
    }
    uint32_t *parent_pd = (uint32_t *)map_highmem_physical(current_cr3 & ~0xfffu,
                                                            PAGE_SIZE, 0x3);
    uint32_t *child_pd = child_pd_phys ? (uint32_t *)map_highmem_physical(
        child_pd_phys, PAGE_SIZE, 0x3) : NULL;
    uint32_t *kernel_pd = (uint32_t *)phys_to_virt(kernel_page_directory_phys);
    if (!child_pd_phys || !parent_pd || !child_pd || !kernel_pd) {
        printf("[do_fork] ERROR: cannot create child page directory\n");
        if (child_pd_phys) pmm_free_page(child_pd_phys);
        pmm_free_page(kstack_phys);
        pmm_free_page(child_phys);
        __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3));
        return NULL;
    }
    memset(child_pd, 0, PAGE_SIZE);
    for (uint32_t i = 0; i < 1024; ++i) {
        uint32_t pde = parent_pd[i];
        if (!(pde & PAGE_PRESENT)) {
            if (i >= 768) child_pd[i] = kernel_pd[i] & ~PAGE_USER;
            continue;
        }
        if (pde & PAGE_USER) {
            uint32_t pt_phys = pmm_alloc_page();
            if (!pt_phys || pt_phys == child_phys ||
                page_in_stack_allocation(pt_phys, kstack_phys) ||
                pt_phys == child_pd_phys) {
                printf("[do_fork] FATAL: overlapping page-table allocation: pt=0x%x task=0x%x kstack=0x%x pd=0x%x\n",
                       pt_phys, child_phys, kstack_phys, child_pd_phys);
                free_unique_pages(child_phys, kstack_phys, child_pd_phys, pt_phys);
                __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
                return NULL;
            }
            uint32_t *parent_pt = (uint32_t *)map_highmem_physical(
                pde & ~0xfffu, PAGE_SIZE, 0x3);
            uint32_t *child_pt = pt_phys ? (uint32_t *)map_highmem_physical(
                pt_phys, PAGE_SIZE, 0x3) : NULL;
            if (!pt_phys || !parent_pt || !child_pt) {
                printf("[do_fork] ERROR: cannot clone user page table %u\n", i);
                if (pt_phys) pmm_free_page(pt_phys);
                pmm_free_page(child_pd_phys);
                pmm_free_page(kstack_phys);
                pmm_free_page(child_phys);
                __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3));
                return NULL;
            }
            memcpy(child_pt, parent_pt, PAGE_SIZE);
            for (uint32_t j = 0; j < 1024; ++j) {
                if (parent_pt[j] & PAGE_PRESENT) {
                    uint32_t va = (i << 22) | (j << 12);
                    /* The user framebuffer window aliases MMIO/video memory,
                     * not ordinary anonymous RAM.  Making it read-only and
                     * resolving the ensuing write fault through COW silently
                     * replaces the device mapping with a private RAM page. */
                    if (va < 0xF0000000u || va >= 0xF0300000u) {
                        parent_pt[j] &= ~PAGE_WRITABLE;
                        child_pt[j] &= ~PAGE_WRITABLE;
                    }
                }
            }
            child_pd[i] = pt_phys | (pde & 0xfffu);
        } else if (i >= 768) {
            child_pd[i] = kernel_pd[i] & ~PAGE_USER;
        }
    }
    child->pde = (uint32_t*)child_pd_phys;
    child->cr3 = (uint32_t*)child_pd_phys;
    child->directory = child->cr3;
    printf("[do_fork] Child private CR3=0x%x (parent=0x%x)\n",
           child_pd_phys, current_cr3 & ~0xfffu);

    // 复制 trapframe
    // ⚠️⚠️⚠️ 关键修复：子进程的内核栈布局必须匹配 switch_to + interrupt_exit 的期望
    //
    // 当子进程第一次被调度时，流程是：
    //   1. switch_to(prev, child)  - 切换到子进程的内核栈
    //      - 恢复 [ebx, esi, edi, ebp] 从栈上
    //      - ret 返回到 schedule()
    //   2. schedule() 返回到 interrupt_exit
    //   3. interrupt_exit 恢复 trapframe 并 iret
    //
    // 因此，子进程的内核栈布局应该是（从低地址到高地址）：
    //   [低地址]
    //   ebp (0)                     <- child->esp 指向这里
    //   edi (0)
    //   esi (0)
    //   ebx (0)
    //   ret_addr (dummy, 指向 schedule 中 switch_to 之后的代码)
    //   ---- trapframe 开始 ----
    //   edi, esi, ebp, oesp, ebx, edx, ecx, eax (pusha)
    //   gs, fs, es, ds (段寄存器)
    //   err, trapno
    //   eip, cs, eflags, esp, ss (CPU 自动压入)
    //   ---- trapframe 结束 ----
    //   [高地址] kstack + PAGE_SIZE

    // 计算 trapframe 位置（在栈顶，76字节）
    child->tf = (struct trapframe*)(kstack_virt + KSTACK_SIZE - sizeof(struct trapframe));

    // ⚠️ 调试：打印 tf 字段的偏移量
    printf("[do_fork] DEBUG: child task struct addr=0x%x\n", (uint32_t)child);
    printf("[do_fork] DEBUG: &child->tf=0x%x, offset=%d\n",
           (uint32_t)&child->tf, (uint32_t)&child->tf - (uint32_t)child);
    printf("[do_fork] DEBUG: child->tf=0x%x (value stored)\n", (uint32_t)child->tf);
    printf("[do_fork] Before memcpy: child->tf=0x%x, parent->tf=0x%x, size=%d\n",
           (uint32_t)child->tf, (uint32_t)parent->tf, sizeof(struct trapframe));

    // 复制 trapframe（现在应该可以正常工作了，因为子进程内核栈已映射到内核页表）
    memcpy(child->tf, parent->tf, sizeof(struct trapframe));

    printf("[do_fork] Trapframe copied successfully\n");

    // 子进程返回 0
    child->tf->eax = 0;

    // 偏移子进程栈: 避免与父进程共享栈位置冲突
    // 父进程从 fork 返回后栈继续变化, 子进程需要独立栈区域
    /* fork preserves the user execution context.  Keep the inherited ESP;
     * the private page directory and COW PTEs isolate later stack writes. */
    printf("[do_fork] Child keeps inherited user ESP: 0x%x\n", child->tf->esp);

    printf("[do_fork] Trapframe copied: eip=0x%x, esp=0x%x\n",
           child->tf->eip, child->tf->esp);
    printf("[do_fork] Parent tf at 0x%x, Child tf at 0x%x, sizeof(tf)=%d\n",
           (uint32_t)parent->tf, (uint32_t)child->tf, sizeof(struct trapframe));

    // ⚠️⚠️⚠️ 关键调试：验证 child->tf 的内容是否正确
    printf("[do_fork] Child trapfield DUMP:\n");
    printf("  eip=0x%x, cs=0x%x, eflags=0x%x\n", child->tf->eip, child->tf->cs, child->tf->eflags);
    printf("  esp=0x%x, ss=0x%x\n", child->tf->esp, child->tf->ss);
    printf("  eax=0x%x, ebx=0x%x, ecx=0x%x, edx=0x%x\n", child->tf->eax, child->tf->ebx, child->tf->ecx, child->tf->edx);
    printf("  esi=0x%x, edi=0x%x, ebp=0x%x\n", child->tf->esi, child->tf->edi, child->tf->ebp);

    // 子进程由 fork 创建独立页目录(cr3), 数据页暂时共享父进程
    // execv 会加载新程序并建立独立映射
    printf("[do_fork] Child has independent PD, shared data pages\n");

    // ⚠️⚠️⚠️ 关键修复：fork的子进程不需要构建switch_to帧！
    // 原因：
    //   1. 子进程状态是PS_CREATED
    //   2. 调度器会直接调用task_to_user_mode_with_task（不走switch_to路径）
    //   3. task_to_user_mode_with_task直接恢复trapframe并iret，不需要switch_to帧
    //
    // 错误的代码（已删除）：
    //   uint32_t *frame_bottom = (uint32_t*)child->tf - 5;
    //   child->esp = (uint32_t)&frame_bottom[0];
    //
    // 正确的逻辑：
    //   child->tf 已经正确复制父进程的trapframe
    //   child->esp 应该指向内核栈顶（不需要修改）
    //   task_to_user_mode_with_task会使用child->tf来恢复用户态
    //
    printf("[do_fork] Child trapframe ready: tf=0x%x, eip=0x%x, esp=0x%x\n",
           (uint32_t)child->tf, child->tf->eip, child->tf->esp);
    printf("[do_fork] Child will enter user mode via task_to_user_mode_with_task\n");

    /* Do not publish a task whose control fields were overwritten while
     * constructing its private address space. */
    if (child->pid == 0 || child->state != PS_CREATED) {
        printf("[do_fork] ERROR: child corrupted before list insertion: pid=%u state=%d expected_state=%d\n",
               child->pid, child->state, PS_CREATED);
        free_unique_pages(child_phys, kstack_phys, child_pd_phys, 0);
        __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
        return NULL;
    }

    // 8. 将子进程加入调度队列
    // ⚠️⚠️⚠️ 关键修复：添加到循环链表中，这样调度器才能找到子进程
    extern struct task_t *combined_task_list;
    extern task_t *current_task[];

    // ⚠️⚠️⚠️ 关键修复：需要找到循环链表的真正头部(PID=1,内核任务)
    // 不能使用 current_task[0],因为它是当前运行的任务(可能是 PID=2)
    // 方法:从 current_task[0] 开始遍历,找到 PID=1 的任务
    struct task_t *first_task = current_task[0];
    struct task_t *temp = first_task;

    // 遍历循环链表,找到 PID=1 (内核任务)
    while (temp != NULL && temp->pid != 1) {
        temp = temp->next;
        if (temp == first_task) {
            // 回到起点了,没找到 PID=1
            printf("[do_fork] ERROR: Cannot find PID=1 in task list!\n");
            break;
        }
    }

    if (temp != NULL && temp->pid == 1) {
        first_task = temp;
    }

    printf("[do_fork] Found first_task: pid=%d\n", first_task ? first_task->pid : -1);

    if (first_task == NULL) {
        // 不应该发生：至少应该有内核任务和父进程
        printf("[do_fork] ERROR: No tasks in system!\n");
        child->next = NULL;
        child->prev = NULL;
    } else {
        // ⚠️⚠️⚠️ 关键修复：找到 first_task 的前驱节点(真正的链表末尾)
        // 在循环链表中: last->next = first_task
        struct task_t *last = first_task->prev;

        if (last == NULL) {
            // 不应该发生：循环链表应该有 prev 指针
            printf("[do_fork] ERROR: first_task->prev is NULL!\n");
            last = first_task;
            while (last->next != NULL && last->next != first_task) {
                last = last->next;
            }
        }

        // 将 child 添加到循环链表的末尾(在 first_task 之前)
        // 原来的链表: ... -> last -> first_task -> ...
        // 新的链表: ... -> last -> child -> first_task -> ...
        last->next = child;
        child->prev = last;
        child->next = first_task;
        first_task->prev = child;

        printf("[do_fork] Added child to circular list: prev->pid=%d, next->pid=%d\n",
               child->prev ? child->prev->pid : -1,
               child->next ? child->next->pid : -1);

        if (child->pid == 0 || child->state != PS_CREATED) {
            printf("[do_fork] ERROR: task fields changed while linking; rolling back\n");
            if (child->prev && child->next) {
                child->prev->next = child->next;
                child->next->prev = child->prev;
            }
            child->prev = NULL;
            child->next = NULL;
            free_unique_pages(child_phys, kstack_phys, child_pd_phys, 0);
            __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3) : "memory");
            return NULL;
        }
    }

    // 同时更新 combined_task_list (用于其他用途，不需要循环)
    if (combined_task_list == NULL) {
        combined_task_list = child;
    }

    // 添加到 CPU 的任务列表
    if (task_list[child->cpu] == NULL) {
        task_list[child->cpu] = child;
    }

    task_count++;
    task_total_count++;

    // 初始化睡眠和调度节点
    llist_init_head(&child->sleep.sleepers);
    llist_init_head(&child->sched_node_storage);
    child->sched_node = &child->sched_node_storage;
    llist_append(sched_root, child->sched_node);

    // ⚠️⚠️⚠️ 关键修复：fork 创建的子进程保持 PS_CREATED 状态！
    // 原因：子进程第一次被调度时，必须走 task_to_user_mode_with_task 路径，
    //       而不是 switch_to 路径！
    //
    // 如果使用 PS_READY，schedule() 会调用 switch_to，
    // 但子进程的栈上没有合法的 C 调用返回地址，会导致 ret 跳飞并 triple fault！
    //
    // 正确流程：
    //   1. fork() 创建子进程，state = PS_CREATED
    //   2. schedule() 检测到 PS_CREATED，调用 task_to_user_mode_with_task
    //   3. task_to_user_mode_with_task 恢复 trapframe 并 iret 到用户态
    //   4. 用户态执行，后续调度时 state = PS_READY/PS_RUNNING，走 switch_to 路径
    //
    // 保持第 650 行设置的 PS_CREATED 状态，不要覆盖！
    // child->state 已经是 PS_CREATED（第 650 行）

    printf("[do_fork] Child PID=%d created successfully, state=%d (PS_CREATED)\n", child->pid, child->state);

    // ⚠️⚠️⚠️ 恢复父进程的 CR3
    /* Sync kernel-half mappings created for child task/kstack into the
     * parent's private page directory before returning from fork. */
    {
        uint32_t *kernel_pd = (uint32_t *)phys_to_virt(kernel_page_directory_phys);
        uint32_t *parent_pd = (uint32_t *)map_highmem_physical(
            current_cr3 & ~0xFFFu, PAGE_SIZE, 0x3);
        if (parent_pd) {
            for (uint32_t i = 768; i < 1024; ++i)
                parent_pd[i] = kernel_pd[i];
        } else {
            printf("[do_fork] WARNING: cannot sync parent kernel mappings\n");
        }
    }
    __asm__ volatile("movl %0, %%cr3" : : "r"(current_cr3));
    printf("[do_fork] Restored CR3: 0x%x -> 0x%x\n", kernel_cr3_value, current_cr3);

    // 返回子进程指针（父进程中会使用）
    return child;
}
