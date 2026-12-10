#include "types.h"
//#include "task.h"
#include "lapic.h"
#include "sched.h"
#include "interrupt.h"
//#include "x86/mmu.h"
#include "x86/io.h"
//#include "page.h"  // mm.h 已经包含了 page.h
#include "multiboot.h"
#include "memlayout.h"
#include "highmem_mapping.h"
#include "mm.h"
#include "segment.h"
//#include "page.h"
#include "param.h"
#include "proc.h"
#include "userboot.h"
#include "printf.h"
/**
 * @brief The currently running taskess on each CPU
 */

#define MAX_CPUS 8

// ⚠️ 全局变量：保存内核页目录的物理地址
// 在内核初始化时设置，do_fork() 需要使用它来映射子进程内存
uint32_t kernel_page_directory_phys = 0;

// ⚠️ 全局变量：用户任务指针
struct task_t *th_u = NULL;

// ⚠️ 调试函数：打印进入task_to_user_mode_with_task
void debug_print_enter(void) {
    printf("[DEBUG] ===== Entering task_to_user_mode_with_task =====\n");
}

// ⚠️ 调试函数：打印tf指针
void debug_print_tf_ptr(uint32_t tf_ptr) {
    printf("[DEBUG] task->tf = 0x%x\n", tf_ptr);
}

// ⚠️ 调试全局变量：用于从汇编代码传递调试信息
volatile uint32_t debug_esp_before_iret = 0;
volatile uint32_t debug_eip_on_stack = 0;
volatile uint32_t debug_cs_on_stack = 0;
volatile uint32_t debug_eflags_on_stack = 0;
volatile uint32_t debug_user_esp_on_stack = 0;  // 用户栈 ESP
volatile uint32_t debug_ss_on_stack = 0;        // 用户栈 SS
volatile uint32_t debug_cr3_before_iret = 0;
volatile uint32_t debug_iret_executed = 0;  // 标记 iret 之后是否立即执行

// ⚠️ 调试函数：打印从tf读取的值
void debug_print_tf_values(uint32_t eip, uint32_t esp, uint32_t eflags) {
    printf("[DEBUG] Read from tf: eip=0x%x, esp=0x%x, eflags=0x%x\n", eip, esp, eflags);
}

extern struct tss_t tss;
uint32_t* pd_user;

task_t* current_task[MAX_CPUS] = { NULL };

task_t* task_list[MAX_CPUS] = { NULL };
task_t* combined_task_list = NULL;

struct llist_header sched_root_head = { &sched_root_head, &sched_root_head };
struct llist_header sched_sleep_head = { &sched_sleep_head, &sched_sleep_head };
struct llist_header *sched_root = &sched_root_head;
struct llist_header *sched_sleep = &sched_sleep_head;

//spinlock_t task_lock[MAX_CPUS] = { 0 };

//struct hashmap* task_by_pid;

uint32_t nextid = 1;

uint32_t task_count = 0;

idle_timer_t* task_idles = NULL, *timer_idles = NULL;

extern int llist_empty(struct llist_header *list);
/* 定义任务入口点 
uint32_t user_entry = (uint32_t)&user_task_main;   // 用户任务入口
uint32_t kernel_entry = (uint32_t)&kernel_task_main; // 内核任务入口*/

//struct task_t *sched_sleep;
uint32_t task_total_count=0;

struct trapframe *iframe;
uint32_t addr;


//extern struct cpu *cpus[MAX_CPUS];



/* 假定这些宏与你内核一致 */
#define USER_CS  ((SEG_UCODE << 3) | DPL_USER)   /* 0x1b in your case */
#define USER_DS  ((SEG_UDATA << 3) | DPL_USER)   /* 0x23 in your case */
//#define FL_IF    0x00000200

/* 内核任务主函数 */
void kernel_task_main(struct task_t* th) {
    printf("Kernel task started\n");
    int i=0;
    if (++i==1)
        printf("Kernel task running...\n");

    /* 内核任务工作 */
    //system_maintenance();

    /* 短暂延迟 */
    for (volatile int j = 0; j < 500000; j++);

    /* 内核任务只执行一次，然后返回让其他任务初始化 */
    printf("Kernel task initialization complete\n");

    // ⚠️⚠️⚠️ 关键修复：内核任务不应该直接返回！
    // 直接返回会导致 CPU 弹出错误的返回地址（栈上的垃圾数据）
    // 正确的做法：检查用户任务是否存在，如果存在则让出CPU

    extern task_t* current_task[];
    extern struct llist_header *sched_root;

    printf("[kernel_task_main] Checking if user task exists...\n");

    // 检查是否有用户任务
    task_t* user_task = NULL;
    if (th->next != NULL && th->next != th) {
        user_task = th->next;  // 假设下一个任务是用户任务
        printf("[kernel_task_main] Found user task: pid=%d, state=%d\n",
               user_task->pid, user_task->state);
    }

    if (user_task != NULL && user_task->state != PS_TERMNAT) {
        printf("[kernel_task_main] User task exists, calling schedule()...\n");

        // 让出 CPU，让调度器选择用户任务
        extern void schedule(void);
        schedule();

        printf("[kernel_task_main] Returned from schedule()\n");
    } else {
        printf("[kernel_task_main] No user task or user task dead, entering idle loop...\n");

        // 进入 idle 循环
        while (1) {
            __asm__ volatile("hlt");  // 节能
        }
    }

    // 永远不会到这里
    printf("[kernel_task_main] ERROR: Should not reach here!\n");
    while (1) {
        __asm__ volatile("hlt");
    }
}

void start_task_user(struct task_t* th, task_entry_callback_t  entry_user){
  start_task( th,  entry_user);
  if (th->entry != NULL) {
        entry_user(th);  // 调用回调函数，传递任务结构体作为参数
    }
   
}


void start_task_kernel(struct task_t* th, task_entry_callback_t  entry_kernel){
   start_task( th,entry_kernel);

   // ⚠️⚠️⚠️ 关键修复：在内核任务的栈上设置初始上下文
   // 这样调度器切换到这个任务时，会"跳转"到 entry_kernel
   //
   // switch_to 的保存顺序（task_impl.s line 43-46）：
   //   pushl %ebp, pushl %edi, pushl %esi, pushl %ebx
   //
   // 所以栈布局（从ESP往高地址）应该是：
   //   [ebp] [edi] [esi] [ebx] [ret_addr]  <- ESP 指向这里（在 ret 之前）
   //
   // switch_to 恢复顺序（task_impl.s line 104-112）：
   //   popl %ebx, popl %esi, popl %edi, popl %ebp, ret
   //
   // 当 switch_to 执行 ret 时，会弹出 ret_addr 并跳转

   uint32_t *kstack = (uint32_t*)th->esp;  // 获取内核栈顶

   // 为寄存器腾出空间（4个寄存器 + 返回地址 = 5个 uint32_t）
   kstack -= 5;

   // 设置初始值（可以是任意值，因为内核任务会覆盖它们）
   kstack[0] = 0;  // ebp
   kstack[1] = 0;  // edi
   kstack[2] = 0;  // esi
   kstack[3] = 0;  // ebx

   // 设置返回地址：指向 entry_kernel
   kstack[4] = (uint32_t)entry_kernel;

   th->esp = (uint32_t)kstack;  // 更新 ESP

   printf("[start_task_kernel] Set up initial stack for task %d: esp=0x%x, ret_addr=0x%x\n",
          th->pid, th->esp, (uint32_t)entry_kernel);

   th->user_stack=0;
}


void
start_task(struct task_t* th, task_entry_callback_t entry) {

    //if(th && !task_terminated(th))return;
    th->entry=entry;

    //llist_append(sched_root->sched_node, th->sched_node);

    // 使用 llist_append 管理 sched_node 链表
    if (sched_root && th->sched_node &&
        th->sched_node->next == th->sched_node &&
        th->sched_node->prev == th->sched_node) {
        llist_append(sched_root, th->sched_node);
    } else {
        /* sched_root is a permanent sentinel initialized in this file. */
    }

    // 关键修复：手动设置 next/prev 指针构建双向链表
    extern struct llist_header *sched_root;
    extern task_t* current_task[];
    struct task_t *first_task = current_task[0];

    printf("[start_task] DEBUG: pid=%d, first_task=0x%x, current_task[0]=0x%x\n",
           th->pid, (uint32_t)first_task, (uint32_t)current_task[0]);

    if (first_task == NULL) {
        // ⚠️ 第一个任务：设置 current_task[0] 但不构建循环链表
        current_task[0] = th;
        th->next = NULL;
        th->prev = NULL;
        printf("[start_task] First task pid=%d, next=NULL, prev=NULL\n", th->pid);
    } else {
        // ⚠️ 后续任务：添加到链表末尾，构建循环链表
        struct task_t *last = first_task;
        while (last->next != NULL && last->next != first_task) {
            last = last->next;
        }

        // 将 th 添加到链表末尾
        last->next = th;
        th->prev = last;
        th->next = first_task;  // 循环链表
        first_task->prev = th;

        printf("[start_task] Added task pid=%d to chain: prev->pid=%d, next->pid=%d\n",
               th->pid, th->prev ? th->prev->pid : -1, th->next ? th->next->pid : -1);
    }

    // ⚠️⚠️⚠️ 关键修复：不要覆盖 PS_CREATED 状态！
    // 原因：first_time_user 检查依赖 state == PS_CREATED
    //      如果设置成 PS_READY，调度器会调用 switch_to 而不是 task_to_user_mode_with_task
    //      这会导致 switch_to 从 trapframe 位置恢复寄存器，破坏 trapframe
    if (th->state != PS_CREATED) {
        th->state = PS_READY;
    }
}


void handle_idle_state(uint8_t cpu) {
    extern void usb_periodic_poll_callback(void);
    usb_periodic_poll_callback();

    if (task_list[cpu] == NULL) __asm__ __volatile__("sti; hlt; cli");
}





// ================================
// 调试函数：用于 task_to_user_mode_with_task
// ================================

extern void debug_print_task_to_user_entry(task_t *task) {
    printf("[task_to_user_mode] ENTRY: task=0x%x, pid=%d\n", (uint32_t)task, task->pid);
    printf("[task_to_user_mode] task->esp=0x%x, task->esp0=0x%x\n", task->esp, task->esp0);
    printf("[task_to_user_mode] task->tf=0x%x, task->user_stack=0x%x\n",
           (uint32_t)task->tf, task->user_stack);
    printf("[task_to_user_mode] task->state=%d, task->cr3=0x%x\n", task->state, (uint32_t)task->cr3);
}

extern void debug_print_task_to_user_tf(struct trapframe *tf) {
    printf("[task_to_user_mode] trapframe at 0x%x:\n", (uint32_t)tf);
    printf("  eip=0x%x, cs=0x%x, eflags=0x%x\n", tf->eip, tf->cs, tf->eflags);
    printf("  esp=0x%x, ss=0x%x\n", tf->esp, tf->ss);
    printf("  ds=0x%x, es=0x%x, fs=0x%x, gs=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
}

extern void debug_print_task_to_user_before_iret(uint32_t eip, uint32_t cs,
                                                  uint32_t eflags, uint32_t esp, uint32_t ss) {
    printf("[task_to_user_mode] About to iret:\n");
    printf("  EIP=0x%x, CS=0x%x (RPL=%d)\n", eip, cs, cs & 3);
    printf("  EFLAGS=0x%x (IF=%d)\n", eflags, (eflags & 0x200) ? 1 : 0);
    printf("  ESP=0x%x, SS=0x%x (RPL=%d)\n", esp, ss, ss & 3);
}

extern void debug_print_task_to_user_after_tss(task_t *task) {
    printf("[task_to_user_mode] TSS.esp0 updated to 0x%x (task->esp0)\n", task->esp0);
    printf("[task_to_user_mode] Segment registers set to 0x%x (USER_DS)\n", USER_DS);
}

// 调试消息字符串
const char debug_msg_regs_restored[] = "[task_to_user_mode] General registers restored from trapframe\n";
const char debug_msg_iret_frame_ready[] = "[task_to_user_mode] IRET frame prepared on stack\n";
const char debug_msg_before_cr3[] = "[task_to_user_mode] Before CR3 switch: CR3=0x%x\n";
const char debug_msg_after_cr3[] = "[task_to_user_mode] After CR3 switch: new CR3=0x%x, TLB flushed\n";
const char debug_msg_seg_restored[] = "[task_to_user_mode] Segment registers restored: DS=ES=FS=GS=0x%x\n";
const char debug_msg_before_iret[] = "[task_to_user_mode] *** ABOUT TO EXECUTE IRET ***\n";

// ================================
// C包装函数：解决调用约定问题
// ================================
__attribute__((noinline))
void task_to_user_mode_with_task_wrapper(struct task_t *task) {
    // ⚠️⚠️⚠️ 先禁用中断，防止在打印过程中发生中断
    __asm__ volatile("cli");

    printf("[task_to_user_mode_wrapper] ENTRY: task=0x%x, task->tf=0x%x\n", (uint32_t)task, (uint32_t)task->tf);

    // 检查 task 指针是否为 NULL（静默检查）
    if (task == 0) {
        __asm__ volatile("hlt");
        while(1) {
            __asm__ volatile("hlt");
        }
    }
    if (task->tf == 0) {
        __asm__ volatile("hlt");
        while(1) {
            __asm__ volatile("hlt");
        }
    }

    // 🔥🔥🔥 关键修复：初始化 FPU/SSE，避免 Trap 28 (#XF) 异常
    // Trap 28 通常由以下原因触发：
    //   1. SSE 指令执行时 CR4.OSFXSR = 0
    //   2. FPU 指令执行时 CR0.TS = 1 (Task Switched)
    //   3. FPU 状态未初始化
    // printf("[task_to_user_mode_wrapper] Initializing FPU/SSE...\n");

    // 读取当前 CR0
    uint32_t cr0;
    __asm__ volatile("movl %%cr0, %0" : "=r"(cr0));

    // 清除 CR0.TS (Task Switched) 和 CR0.EM (Emulation)
    // TS=0 允许 FPU 指令执行
    // EM=0 使用真正的 FPU（而不是软件模拟）
    cr0 &= ~(1 << 3);  // 清除 TS (bit 3)
    cr0 &= ~(1 << 2);  // 清除 EM (bit 2)

    // 设置 CR0.MP (Monitor co-processor) = 1
    cr0 |= (1 << 1);   // 设置 MP (bit 1)

    __asm__ volatile("movl %0, %%cr0" : : "r"(cr0));

    // 读取当前 CR4
    uint32_t cr4;
    __asm__ volatile("movl %%cr4, %0" : "=r"(cr4));

    // 设置 CR4.OSFXSR (bit 9) = 1，启用 SSE 支持
    cr4 |= (1 << 9);

    // 设置 CR4.OSXMMEXCPT (bit 10) = 1，启用 SSE 异常支持
    cr4 |= (1 << 10);

    __asm__ volatile("movl %0, %%cr4" : : "r"(cr4));

    // 初始化 FPU 状态
    __asm__ volatile("fninit");

    // printf("[task_to_user_mode_wrapper] FPU/SSE initialized ✅\n");
    // printf("[task_to_user_mode_wrapper] CR0=0x%x, CR4=0x%x\n", cr0, cr4);

    // 🔥🔥🔥 调试：打印 trapframe 的原始内存内容
    printf("[task_to_user_mode_wrapper] Raw trapframe memory dump (76 bytes):\n");
    uint32_t *tf_raw = (uint32_t *)task->tf;
    for (int i = 0; i < 19; i++) {  // 76 bytes / 4 = 19 个 uint32_t
        printf("  [+%2d] 0x%x", i*4, tf_raw[i]);
        if ((i + 1) % 4 == 0) printf("\n");
    }

    // ⚠️⚠️⚠️ 完全禁用所有printf，防止在中断处理程序中调用printf
    // printf("[task_to_user_mode_wrapper] BEFORE CALL:\n");
    // printf("  task=0x%x, tf=0x%x\n", (uint32_t)task, (uint32_t)task->tf);

    // 🔥 打印trapframe原始内存内容来检查eflags位置
    // printf("  Raw trapframe dump (bytes 56-72):\n");
    // uint8_t *tf_bytes = (uint8_t *)task->tf;
    // printf("    [+56] eip = 0x%x\n", *(uint32_t*)(tf_bytes + 56));
    // printf("    [+60] cs  = 0x%x\n", *(uint32_t*)(tf_bytes + 60));
    // printf("    [+64] efl = 0x%x\n", *(uint32_t*)(tf_bytes + 64));
    // printf("    [+68] esp = 0x%x\n", *(uint32_t*)(tf_bytes + 68));
    // printf("    [+72] ss  = 0x%x\n", *(uint32_t*)(tf_bytes + 72));

    // printf("  tf->eip=0x%x, tf->cs=0x%x, tf->eflags=0x%x\n",
    //        task->tf->eip, task->tf->cs, task->tf->eflags);
    // printf("  tf->esp=0x%x, tf->ss=0x%x\n", task->tf->esp, task->tf->ss);
    // printf("  tf+56 (EIP offset) should be at: 0x%x\n", (uint32_t)task->tf + 56);

    // ⚠️⚠️⚠️ 关键修复：在调用 task_to_user_mode_with_task 之前禁用中断！
    __asm__ volatile("cli");

    task_to_user_mode_with_task(task);

    // 不会返回到这里
    __asm__ volatile("hlt");  // 如果返回了,说明有错误
    while(1) {
        __asm__ volatile("hlt");
    }
}
