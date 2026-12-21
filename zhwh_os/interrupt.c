#include "types.h"
#include "param.h"
//#include "x86/mmu.h"
#include "x86/io.h"
#include "proc.h"
#include "interrupt.h"
#include "printf.h"
#include "vga.h"
#include "page.h"
#include "highmem_mapping.h"

#include "sched.h"
#include "task.h"
#include "lapic.h"
#include "syscall.h"

extern void alltraps(void);
extern task_t* current_task[8];
// Interrupt descriptor table (shared by all CPUs).
struct gatedesc idt[256];
extern uint32_t vectors[];  // in vectors.S: array of 256 entry pointers
//struct spinlock tickslock;
uint32_t ticks;
void
trap(){}

void
tvinit(void)
{
  int i;

  for(i = 0; i < 256; i++){
    SETGATE(idt[i], 0, SEG_KCODE<<3, vectors[i], 0);
    if(i==36){
        printf("[tvinit] IRQ36 gate: offset=0x%x, seg=0x%x, type=%d, dpl=%d, p=%d\n",
               (uint32_t)vectors[36], SEG_KCODE<<3,idt[36].type, idt[36].dpl, idt[36].p);
        // ðŸ”¥ ç§»é™¤ sti() - åœ¨IDTåˆå§‹åŒ–æœŸé—´å¯ç”¨ä¸­æ–­ä¼šå¯¼è‡´ç³»ç»Ÿå´©æºƒ
    }
  }
  // 

  // ðŸ”¥ðŸ”¥ è¯¦ç»†è°ƒè¯•ï¼šåœ¨ä½¿ç”¨ vectors[T_SYSCALL] ä¹‹å‰æ£€æŸ¥å…¶å€?
  printf("[tvinit] Debug before SETGATE:\n");
  printf("  vectors base address=0x%x\n", (uint32_t)vectors);
  printf("  vectors[T_SYSCALL] addr=0x%x (direct)\n", (uint32_t)(&vectors[T_SYSCALL]));
  printf("  vectors[T_SYSCALL] value=0x%x (direct)\n", vectors[T_SYSCALL]);

  // ä½¿ç”¨ä¸´æ—¶å˜é‡å­˜å‚¨ vectors[T_SYSCALL] çš„å€?
  uint32_t tmp_vector = vectors[T_SYSCALL];//vectors[T_SYSCALL];
  printf("  tmp_vector stored as=0x%x\n", tmp_vector);

  // è®¾ç½®ç³»ç»Ÿè°ƒç”¨é—?
  SETGATE(idt[T_SYSCALL], 1, SEG_KCODE<<3, tmp_vector, DPL_USER);

  // è°ƒè¯•ï¼šæ‰“å°ç³»ç»Ÿè°ƒç”¨é—¨çš„è®¾ç½?
  printf("[tvinit] System call gate (IDT[%d]):\n", T_SYSCALL);
  printf("  offset=0x%x, seg=0x%x, type=%d, dpl=%d, present=%d\n",
         tmp_vector, SEG_KCODE<<3,
         idt[T_SYSCALL].type, idt[T_SYSCALL].dpl, idt[T_SYSCALL].p);
  printf("  vector128 address=0x%x (tmp variable)\n", tmp_vector);

  // ðŸ”¥ å†æ¬¡æ£€æŸ?vectors[T_SYSCALL] çš„å€?
  printf("[tvinit] After SETGATE - vectors[T_SYSCALL]=0x%x\n", vectors[T_SYSCALL]);

  // ðŸ”¥ è¯Šæ–­ï¼šæ‰“å°å…³é”?IDT é¡¹ï¼ˆTrap 13, Trap 19, IRQ 0ï¼?
  printf("[tvinit] Trap 13 (GP Fault): offset=0x%x, seg=0x%x, type=%d, dpl=%d, p=%d\n",
         (uint32_t)vectors[13], SEG_KCODE<<3, idt[13].type, idt[13].dpl, idt[13].p);
  printf("[tvinit] Trap 19 (SIMD): offset=0x%x, seg=0x%x, type=%d, dpl=%d, p=%d\n",
         (uint32_t)vectors[19], SEG_KCODE<<3, idt[19].type, idt[19].dpl, idt[19].p);
  printf("[tvinit] IRQ 0 (Timer): offset=0x%x, seg=0x%x, type=%d, dpl=%d, p=%d\n",
         (uint32_t)vectors[32], SEG_KCODE<<3, idt[32].type, idt[32].dpl, idt[32].p);

  //initlock(&tickslock, "time");
}

void
idtinit(void)
{
  lidt(idt, sizeof(idt));
}

#define KERNEL_DS (SEG_KDATA << 3)

// å¤–éƒ¨å£°æ˜Žå½“å‰è¿›ç¨‹ï¼ˆå¦‚éœ€è°ƒåº¦ï¼?
extern struct task_t *current;
extern int need_resched;

// å¤–éƒ¨å£°æ˜Ždo_exitå‡½æ•°
extern void do_exit(int code);

static void stop_on_kernel_exception(struct trapframe *tf, const char *name)
{
    char line1[48], line2[48], line3[48];
    extern int snprintf(char *, unsigned int, const char *, ...);
    extern void vga_panic_screen(const char *, const char *, const char *, const char *);

    __asm__ volatile("cli");
    snprintf(line1, sizeof(line1), "vector=%u err=0x%x", tf->trapno, tf->err);
    snprintf(line2, sizeof(line2), "EIP=0x%x CS=0x%x", tf->eip, tf->cs);
    snprintf(line3, sizeof(line3), "ESP=0x%x EFLAGS=0x%x", tf->esp, tf->eflags);
    vga_panic_screen(name, line1, line2, line3);
    for (;;) __asm__ volatile("cli; hlt");
}

// å¤„ç†é™¤é›¶é”™è¯¯ (trapno=0)
void handle_divide_error(struct trapframe *tf) {
    extern task_t *current_task[];

    // ðŸ”¥ è°ƒè¯•ï¼šæ‰“å?tf æŒ‡é’ˆå’ŒåŽŸå§‹æ ˆå†…å®¹
    uint32_t tf_ptr = (uint32_t)tf;
    uint32_t *raw_stack = (uint32_t *)tf_ptr;

    printf("\n========== DIVIDE ERROR (Kernel Mode) ==========\n");
    printf("  tf pointer = 0x%x\n", tf_ptr);
    printf("  Raw stack[0-4] = 0x%x 0x%x 0x%x 0x%x 0x%x\n",
           raw_stack[0], raw_stack[1], raw_stack[2], raw_stack[3], raw_stack[4]);
    printf("  Raw stack[5-9] = 0x%x 0x%x 0x%x 0x%x 0x%x\n",
           raw_stack[5], raw_stack[6], raw_stack[7], raw_stack[8], raw_stack[9]);
    printf("  Raw stack[10-14] = 0x%x 0x%x 0x%x 0x%x 0x%x\n",
           raw_stack[10], raw_stack[11], raw_stack[12], raw_stack[13], raw_stack[14]);
    printf("==================================================\n");

    task_t *task = current_task[logical_cpu_id()];
    if (!task) {
        // ðŸ”¥ å†…æ ¸åˆå§‹åŒ–é˜¶æ®µçš„é™¤é›¶é”™è¯¯ - æ‰“å°è¯¦ç»†ä¿¡æ¯å¹¶è·³è¿?
        printf("  No current task - this is a kernel divide error!\n");
        printf("  EIP=0x%x, CS=0x%x, EFLAGS=0x%x\n", tf->eip, tf->cs, tf->eflags);
        printf("  EAX=0x%x, EBX=0x%x, ECX=0x%x, EDX=0x%x\n", tf->eax, tf->ebx, tf->ecx, tf->edx);
        printf("  ESI=0x%x, EDI=0x%x, EBP=0x%x, ESP=0x%x\n", tf->esi, tf->edi, tf->ebp, tf->esp);
        printf("  DS=0x%x, ES=0x%x, FS=0x%x, GS=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
        printf("==================================================\n");

        // ðŸ”¥ å°è¯•è·³è¿‡è§¦å‘é™¤é›¶é”™è¯¯çš„æŒ‡ä»?
        // å¤§å¤šæ•°é™¤é›¶æŒ‡ä»¤æ˜¯ 2-3 å­—èŠ‚ï¼Œæˆ‘ä»¬è·³è¿?3 å­—èŠ‚
        tf->eip += 3;
        printf("[DIVIDE ERROR] Skipped 3 bytes, continuing at EIP=0x%x\n", tf->eip);
        return;
    }

    // æœ‰ä»»åŠ¡çš„é™¤é›¶é”™è¯¯ - ç»ˆæ­¢ä»»åŠ¡
    printf("[DIVIDE ERROR] Task %d divided by zero at EIP=0x%x\n",
           task->pid, tf->eip);
    printf("[DIVIDE ERROR] Terminating task...\n");

    // ç»ˆæ­¢å‡ºé”™çš„ä»»åŠ?
    do_exit(-1);

    // do_exit ä¼šè®¾ç½?need_resched=1ï¼Œè°ƒåº¦å™¨ä¼šåœ¨ interrupt_exit ä¸­å¤„ç?
    // ä»»åŠ¡ä¸ä¼šè¿”å›žåˆ°è¿™é‡Œç»§ç»­æ‰§è¡?
}
//void handle_page_fault(struct trapframe *tf){};
// æ—¶é’Ÿä¸­æ–­è®¡æ•°å™?
static uint32_t timer_ticks = 0;
#define TIME_SLICE 10  // æ¯?0ä¸ªæ—¶é’Ÿä¸­æ–­è§¦å‘ä¸€æ¬¡è°ƒåº?

void handle_timer_interrupt(struct trapframe *tf){
    extern uint32_t ticks;
    ticks++;
    timer_ticks++;


    // æ¯ä¸ªæ—¶é—´ç‰‡æ£€æŸ¥æ˜¯å¦éœ€è¦è°ƒåº?
    if (timer_ticks >= TIME_SLICE) {
        timer_ticks = 0;

        // è®¾ç½®éœ€è¦é‡æ–°è°ƒåº¦æ ‡å¿?
        extern int need_resched;
        need_resched = 1;

        // æ³¨æ„ï¼šå®žé™…çš„è°ƒåº¦ä¼šåœ¨ä¸­æ–­è¿”å›žåŽå‘ç”?
        // è¿™æ ·å¯ä»¥é¿å…åœ¨ä¸­æ–­å¤„ç†å‡½æ•°ä¸­ç›´æŽ¥è°ƒåº¦
    }
};
void handle_keyboard_interrupt(struct trapframe *tf){
    // è°ƒç”¨é”®ç›˜é©±åŠ¨çš„ä¸­æ–­å¤„ç†å‡½æ•?
    extern void keyboard_handler(void);
    keyboard_handler();
};
// ... å…¶ä»–ä¸­æ–­å¤„ç†å‡½æ•° ...

// å?259Aå‘é€ä¸­æ–­ç»“æŸä¿¡å·ï¼ˆEOIï¼?
static void send_eoi(int irq) {
    if (irq >= 8) {
        outb(0xA0, 0x20);  // ä»?259A
    }
    outb(0x20, 0x20);      // ä¸?259A
}
// ç³»ç»Ÿè°ƒç”¨ï¼šå¤„ç†ç”¨æˆ·è¿›ç¨‹ä¸»åŠ¨é˜»å¡?
static int sys_block(struct trapframe *tf) {
    // 1. æ£€æŸ¥å½“å‰è¿›ç¨‹åˆæ³•æ€?

    current=current_task[logical_cpu_id()];
    if (!current) return -1;

    // 2. å…³ä¸­æ–­ï¼Œä¿æŠ¤é˜Ÿåˆ—æ“ä½œ
    cli();

    // 3. ä¿®æ”¹è¿›ç¨‹çŠ¶æ€ä¸ºé˜»å¡žæ€?
    current->state = PS_BLOCKED;

    // 4. å°†è¿›ç¨‹ä»Žå°±ç»ªé˜Ÿåˆ—ç§»é™¤ï¼ˆå…³é”®ï¼šå¦åˆ™è°ƒåº¦å™¨ä»ä¼šé€‰ä¸­ï¼?
            llist_delete(current->sched_node);

    // 5. å¼€ä¸­æ–­å¹¶è§¦å‘è°ƒåº?
    sti();
    need_resched = 1;
    schedule();  // å†…æ ¸ä¸­è°ƒç”¨è°ƒåº¦å™¨ï¼Œåˆ‡æ¢åˆ°å…¶ä»–è¿›ç¨‹

    return 0;
}

// âš ï¸âš ï¸âš ï¸ å…³é”®ä¿®å¤ï¼šåœ¨ä¸­æ–­è¿”å›žå‰æ£€æŸ?need_resched æ ‡å¿—
//      ç”¨äºŽå®žçŽ° syscall_yield() çš„è°ƒåº¦åŠŸèƒ?
void check_and_schedule(struct trapframe *tf) {
    extern int need_resched;

    // æ£€æŸ¥æ˜¯å¦éœ€è¦è°ƒåº?
    if (need_resched) {
        // æ¸…é™¤æ ‡å¿—
        need_resched = 0;

        // åªåœ¨ç”¨æˆ·æ€ä¸­æ–­æ—¶è°ƒåº¦ï¼ˆæ£€æŸ¥æ®µé€‰æ‹©å­çš„ RPL ä½ï¼‰
        if ((tf->cs & 3) == 3) {
            // ç”¨æˆ·æ€ä¸­æ–­ï¼šè°ƒç”¨è°ƒåº¦å™?
            extern void schedule(void);
            schedule();
        }
    }
}

// è¯?CR2: Page Fault æ—?CPU ä¼šæŠŠå‡ºé”™çš„è™šæ‹Ÿåœ°å€æ”¾åœ¨ CR2
static inline uint32_t readcr2(void) {
    uint32_t val;
    asm volatile("mov %%cr2, %0" : "=r"(val));
    return val;
}

// åˆ·æ–°å•é¡µ TLB
static inline void flush_tlb_single(uint32_t vaddr) {
    asm volatile ("invlpg (%0)" :: "r"(vaddr) : "memory");
}

// COW (Copy-On-Write) é¡µé”™è¯¯å¤„ç?
static int handle_cow_fault(uint32_t fault_va, uint32_t err) {
    extern task_t *current_task[];
    extern uint32_t pmm_alloc_page(void);

    // å¿…é¡»æ˜¯ï¼šUSER | WRITE | PRESENT
    if ((err & 0x7) != 0x7)
        return 0;  // ä¸æ˜¯ COW

    task_t *cur = current_task[logical_cpu_id()];
    if (!cur)
        return 0;

    // èŽ·å–å½“å‰é¡µç›®å½?
    // âš ï¸ CR3 çš„ä½Ž 12 ä½æ˜¯æ ‡å¿—ä½ï¼Œéœ€è¦æ¸…é™¤æ‰èƒ½å¾—åˆ°ç‰©ç†åœ°å€
    uint32_t pd_phys = (uint32_t)cur->cr3 & ~0xFFFu;
    uint32_t *pd = (uint32_t *)map_highmem_physical(pd_phys, PAGE_SIZE, 0x3);
    if (!pd)
        return 0;

    uint32_t pdi = fault_va >> 22;
    uint32_t pti = (fault_va >> 12) & 0x3FF;

    // æ£€æŸ¥é¡µç›®å½•é¡?
    if (!(pd[pdi] & 0x1))
        return 0;  // é¡µè¡¨ä¸å­˜åœ?

    // èŽ·å–é¡µè¡¨
    uint32_t pt_phys = pd[pdi] & ~0xFFFu;
    uint32_t *pt = (uint32_t *)map_highmem_physical(pt_phys, PAGE_SIZE, 0x3);
    if (!pt)
        return 0;
    uint32_t pte = pt[pti];

    // å¦‚æžœå·²ç»å¯å†™ï¼Œé‚£ä¸æ˜¯ COW
    if (!(pte & 0x1) || (pte & 0x2))
        return 0;

    // ===============================
    // çœŸæ­£çš?COW å¤„ç†å¼€å§?
    // ===============================

    // âš ï¸ æš‚æ—¶ç¦ç”¨ printf
    // printf("[COW] Fault at 0x%x, allocating new page...\n", fault_va);

    uint32_t old_phys = pte & ~0xFFF;

    // åˆ†é…æ–°ç‰©ç†é¡µ
    uint32_t new_phys = pmm_alloc_page();
    if (!new_phys) {
        // âš ï¸ æš‚æ—¶ç¦ç”¨ printf
        // printf("[COW] Out of memory!\n");
        return 0;
    }

    // æ‹·è´åŽŸé¡µé¢å†…å®?
    void *new_page = map_highmem_physical(new_phys, PGSIZE, 0x3);
    void *old_page = map_highmem_physical(old_phys, PGSIZE, 0x3);
    if (!new_page || !old_page)
        return 0;
    memcpy(new_page, old_page, PGSIZE);

    // æ›´æ–° PTEï¼šæŒ‡å‘æ–°é¡?+ å¯å†™
    pt[pti] = new_phys | 0x7;  // PRESENT | WRITABLE | USER

    // åˆ·æ–°å•é¡µ TLB
    flush_tlb_single(fault_va);

    // âš ï¸ æš‚æ—¶ç¦ç”¨ printf
    // printf("[COW] Page copied: 0x%x -> 0x%x\n", old_phys, new_phys);
    return 1;  // COW å¤„ç†æˆåŠŸ
}

void handle_page_fault(struct trapframe *tf) {
    uint32_t fault_va = readcr2();
    uint32_t err = tf->err;

    // ðŸ” è¯Šæ–­è¾“å‡ºï¼šæ‰“å°é¡µé¢é”™è¯¯åœ°å€
    extern void printf(const char* fmt, ...);
    printf("[PF] fault_addr=0x%x err=0x%x eip=0x%x\n",
           fault_va, err, tf->eip);

    // å°è¯• COW å¤„ç†
    if (handle_cow_fault(fault_va, err)) {
        // COW å¤„ç†æˆåŠŸï¼Œç›´æŽ¥è¿”å›žç”¨æˆ·æ€ç»§ç»­æ‰§è¡?
        return;
    }

    // ä¸æ˜¯ COWï¼ŒæŒ‰æ™®é€šé¡µé”™è¯¯å¤„ç†
    // ðŸ”§ ä¿®å¤ï¼šæœªå¤„ç†çš„é¡µé¢é”™è¯¯åº”è¯¥ç»ˆæ­¢ä»»åŠ?
    extern void do_exit(int);

    // âš ï¸ å…³é”®ä¿®å¤ï¼šæ­£ç¡®åˆ¤æ–­æ˜¯ç”¨æˆ·æ€è¿˜æ˜¯å†…æ ¸æ€é¡µé”™è¯¯
    // ä¸èƒ½ä½¿ç”¨ user_stack åˆ¤æ–­ï¼Œåº”è¯¥æ£€æŸ?CS çš?RPL ä½?
    bool is_user_mode = (tf->cs & 3) == 3;

    if (is_user_mode) {
        // ç”¨æˆ·ä»»åŠ¡è§¦å‘é¡µé¢é”™è¯¯ï¼Œå¯èƒ½æ˜¯ç¨‹åºé”™è¯¯æˆ–å†…å­˜ä¸è¶?
        printf("[PF] User task page fault, terminating\n");
        // ç»ˆæ­¢ä»»åŠ¡å¹¶è¿”å›žé”™è¯¯ç 
        do_exit(-1);  // ä½¿ç”¨ -1 è¡¨ç¤ºå¼‚å¸¸é€€å‡?
    } else {
        // å†…æ ¸ä»»åŠ¡è§¦å‘é¡µé¢é”™è¯¯ï¼Œè¿™æ˜¯ä¸¥é‡çš„å†…æ ¸ bug
        printf("[PF] Kernel page fault, halting\n");
        {
            extern uint32_t kernel_page_directory_phys;
            extern int page_fault_probe(uint32_t, uint32_t, uint32_t *, uint32_t *, uint32_t *);
            uint32_t cr3, pde, pte, word;
            __asm__ volatile("movl %%cr3, %0" : "=r"(cr3));
            printf("[PF] CR3=0x%x kernel_CR3=0x%x EBP=0x%x\n",
                   cr3, kernel_page_directory_phys, tf->ebp);
            page_fault_probe(cr3, fault_va, &pde, &pte, 0);
            printf("[PF] active PDE=0x%x PTE=0x%x\n", pde, pte);
            page_fault_probe(kernel_page_directory_phys, fault_va, &pde, &pte, 0);
            printf("[PF] kernel PDE=0x%x PTE=0x%x\n", pde, pte);
            printf("[PF] EAX=0x%x EDX=0x%x ECX=0x%x\n", tf->eax, tf->edx, tf->ecx);
            /* Frame-pointer ABI: +4 caller, +8 destination, +12 source.
             * +16 is remaining length in the current unoptimised memcpy. */
            if (tf->ebp >= 0xc0000000u && tf->ebp <= 0xffffffe8u) {
                for (uint32_t offset = 0; offset <= 16; offset += 4) {
                    if (page_fault_probe(cr3, tf->ebp + offset, &pde, &pte, &word))
                        printf("[PF] frame+%u=0x%x\n", offset, word);
                    else
                        printf("[PF] frame+%u unavailable\n", offset);
                }
            }
        }
        printf("[PF] This is a KERNEL BUG - fault in kernel mode!\n");
        printf("[PF] fault_addr=0x%x, eip=0x%x, cs=0x%x\n", fault_va, tf->eip, tf->cs);
        extern void klog_save_to_ramfs(void);
        klog_save_to_ramfs();
        {
            char line1[48];
            char line2[48];
            char line3[48];
            extern int snprintf(char *, unsigned int, const char *, ...);
            snprintf(line1, sizeof(line1), "Fault addr: 0x%x", fault_va);
            snprintf(line2, sizeof(line2), "EIP: 0x%x  ERR: 0x%x", tf->eip, err);
            snprintf(line3, sizeof(line3), "CS: 0x%x  EFLAGS: 0x%x", tf->cs, tf->eflags);
            vga_panic_screen("KERNEL PANIC: Page Fault", line1, line2, line3);
        }

        __asm__ volatile("cli; hlt; jmp .");
    }
    }

void handle_page_fault_(struct trapframe *tf) {
    uint32_t fault_va = readcr2();

    // ðŸ”¥ å¯ç”¨é¡µé”™è¯¯è°ƒè¯•ä¿¡æ?
    printf("\n[Page Fault] cr2 = 0x%x\n", fault_va);
    printf("  EIP=0x%x, ESP=0x%x\n", tf->eip, tf->esp);

    // è¿™é‡Œä½ å¯ä»¥æ ¹æ?err åˆ†æžæ˜¯è¯»/å†™ï¼Œç”¨æˆ·/å†…æ ¸ ç­‰é”™è¯?
    if ((tf->err & 1) == 0)
        printf("  -> caused by non-present page\n");
    if (tf->err & 2)
        printf("  -> caused by write\n");
    else
        printf("  -> caused by read\n");
    if (tf->err & 4)
        printf("  -> caused in user mode\n");
    else
        printf("  -> caused in kernel mode\n");

    printf("Page Fault!\n");
}

// æ‰“å°åŽŸå§‹æ ˆå†…å®¹ç”¨äºŽè°ƒè¯?
void print_raw_stack(uint32_t *esp) {
    // âš ï¸âš ï¸âš ï¸ æš‚æ—¶ç¦ç”¨æ‰€æœ?printfï¼?
    // printf("[RAW] ESP=%p, dumping first 20 dwords:\n", esp);
    // for (int i = 0; i < 20; i++) {
    //     printf("[RAW] esp+%d (0x%x): 0x%x", i*4, i*4, esp[i]);
    //     ... (æ‰€æœ‰å…¶ä»?printf)
    // }
    // printf("[RAW] End of dump\n");
}
// VGA é¢œè‰²å‡½æ•°
extern void vga_setcolor(uint8_t fg, uint8_t bg);
#define SET_COLOR_RED()     vga_setcolor(4, 0)   // çº¢å­—é»‘åº•
// ä¸­æ–­å¤„ç†ä¸»å‡½æ•?
void do_irq_handler(struct trapframe *tf) {
    // âš ï¸âš ï¸âš ï¸ è°ƒè¯•ï¼šæ‰“å°åŽŸå§?trapframe å†…å­˜
    // âš ï¸âš ï¸âš ï¸ é‡è¦ï¼šprintf ä¼šç ´åæ®µå¯„å­˜å™¨ï¼åªèƒ½ç”¨äºŽè°ƒè¯•ï¼Œä¸èƒ½åœ¨ç”Ÿäº§ä»£ç ä¸­ä½¿ç”¨ï¼
    // âš ï¸âš ï¸âš ï¸ å¦‚æžœå¯ç”¨ printfï¼Œå¿…é¡»åœ¨ printf åŽæ¢å¤æ­£ç¡®çš„æ®µå¯„å­˜å™¨å€?
    // printf("\n========== TRAP %d DEBUG ==========\n", tf->trapno);
    // printf("  EIP=0x%x, CS=0x%x, EFLAGS=0x%x\n", tf->eip, tf->cs, tf->eflags);
    // printf("  ERR=0x%x, ESP=0x%x\n", tf->err, tf->esp);
    // printf("  EAX=0x%x, EBX=0x%x, ECX=0x%x, EDX=0x%x\n", tf->eax, tf->ebx, tf->ecx, tf->edx);
    // printf("  ESI=0x%x, EDI=0x%x, EBP=0x%x\n", tf->esi, tf->edi, tf->ebp);
    // printf("  DS=0x%x, ES=0x%x, FS=0x%x, GS=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
    // printf("====================================\n");
    
    #ifdef DEBUG_IRQ_PRINT
    printf("\n[ do_irq_handler] TRAP %d DEBUG ==========\n", tf->trapno);

    // ðŸ”¥ æ‰“å°åŽŸå§‹å†…å­˜ï¼ˆå‰ 19 ä¸?uint32_tï¼?
    uint32_t *raw = (uint32_t *)tf;
    printf("  Raw memory [0-19]: ");
    for (int i = 0; i < 19; i++) {
        printf("[%d]=0x%x ", i, raw[i]);
    }
    printf("\n");

    printf("  EIP=0x%x, CS=0x%x, EFLAGS=0x%x\n", tf->eip, tf->cs, tf->eflags);
    printf("  ERR=0x%x, ESP=0x%x\n", tf->err, tf->esp);
    printf("  EAX=0x%x, EBX=0x%x, ECX=0x%x, EDX=0x%x\n", tf->eax, tf->ebx, tf->ecx, tf->edx);
    printf("  ESI=0x%x, EDI=0x%x, EBP=0x%x\n", tf->esi, tf->edi, tf->ebp);
    printf("  DS=0x%x, ES=0x%x, FS=0x%x, GS=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
    printf("====================================\n");
    #endif



    // ðŸ”¥ðŸ”¥ è¯¦ç»†å¯„å­˜å™¨æ‰“å°ï¼ˆç”¨äºŽè¯Šæ–­ Trap 19/13 é—®é¢˜ï¼?
    // âš ï¸âš ï¸âš ï¸ ç¦ç”¨ printfï¼Œé¿å…åœ¨å¤„ç† Trap 19 æ—¶å†æ¬¡è§¦å?Trap 19
    if(tf->trapno == 19 || tf->trapno == 13) {
        // ç›´æŽ¥ä½¿ç”¨ä¸²å£è¾“å‡ºï¼Œä¸è°ƒç”¨ printf
        // printf("\n========== TRAP %d DEBUG ==========\n", tf->trapno);
        // printf("  EIP=0x%x, CS=0x%x, EFLAGS=0x%x\n", tf->eip, tf->cs, tf->eflags);
        // printf("  ERR=0x%x, ESP=0x%x\n", tf->err, tf->esp);
        // printf("  EAX=0x%x, EBX=0x%x, ECX=0x%x, EDX=0x%x\n", tf->eax, tf->ebx, tf->ecx, tf->edx);
        // printf("  ESI=0x%x, EDI=0x%x, EBP=0x%x\n", tf->esi, tf->edi, tf->ebp);
        // printf("  DS=0x%x, ES=0x%x, FS=0x%x, GS=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
        // printf("====================================\n");

        // ðŸ”¥ æš‚æ—¶è·³è¿‡ Trap 19ï¼Œé˜²æ­¢æ— é™é€’å½’
        if(tf->trapno == 19) {
            // Trap 19 (SIMD) - å¯èƒ½æ˜?FPU/SSE é—®é¢˜
            // è·³è¿‡è§¦å‘å¼‚å¸¸çš„æŒ‡ä»¤ï¼Œç»§ç»­æ‰§è¡Œ
            tf->eip += 3;  // è·³è¿‡ 3 å­—èŠ‚æŒ‡ä»¤
            return;
        }
    }
    else if(tf->trapno ==32 || tf->trapno ==33 || tf->trapno ==128){
        //
    }
    else{
        //SET_COLOR_RED();
        //printf("[IRQ] tf->trapno=%d\n", tf->trapno);
    }
    
    // âš ï¸âš ï¸âš ï¸ æš‚æ—¶ç¦ç”¨æ‰€æœ?printf è°ƒè¯•ï¼?
    // åŽŸå› ï¼šprintf ä¼šä½¿ç”?ES å¯„å­˜å™¨è®¿é—®å­—ç¬¦ä¸²ï¼Œç ´åæ ˆä¸Šä¿å­˜çš„ ES å€?
    // å¯¼è‡´åŽç»­æ¢å¤æ—¶ä½¿ç”¨é”™è¯¯çš„ ES å€¼ï¼Œé€ æˆç³»ç»Ÿå´©æºƒ

    // printf("\n========== IRQ ENTRY ==========\n");
    

    // // âš ï¸ æ‰“å°åŽŸå§‹æ ˆå†…å®¹æ¥éªŒè¯ç»“æž„ä½“å¸ƒå±€
    // print_raw_stack((uint32_t*)tf);

    // printf("[IRQ] trapno=%d, err=%d, eip=0x%x, cs=0x%x\n", tf->trapno, tf->err, tf->eip, tf->cs);
    // printf("[IRQ] eax=0x%x, ebx=0x%x, ecx=0x%x, edx=0x%x\n", tf->eax, tf->ebx, tf->ecx, tf->edx);
    // printf("[IRQ] esi=0x%x, edi=0x%x, ebp=0x%x, esp=0x%x\n", tf->esi, tf->edi, tf->ebp, tf->esp);
    // printf("[IRQ] ds=0x%x, es=0x%x, fs=0x%x, gs=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
    // printf("[IRQ] eflags=0x%x, user_esp=0x%x, user_ss=0x%x\n", tf->eflags, tf->esp, tf->ss);
    // printf("==============================\n\n");


    if(tf->trapno == T_SYSCALL){
        // âš ï¸âš ï¸âš ï¸ æš‚æ—¶ç¦ç”¨ syscall è°ƒè¯•æ‰“å°ï¼?
        // åŽŸå› ï¼šprintf ä¼šä½¿ç”?ES å¯„å­˜å™¨è®¿é—®å­—ç¬¦ä¸²ï¼Œç ´åæ ˆä¸Šä¿å­˜çš„ ES å€?
        // printf("[syscall] num=%d (eax=%d, ebx=%x, ecx=%x, edx=%x)\n",
        //        tf->eax, tf->eax, tf->ebx, tf->ecx, tf->edx);
        // printf("[syscall] eip=0x%x, esp=0x%x, cs=0x%x, ds/es/fs/gs=0x%x/0x%x/0x%x/0x%x\n",
        //        tf->eip, tf->esp, tf->cs, tf->ds, tf->es, tf->fs, tf->gs);
        /*
         * Long-running device syscalls (most notably Wi-Fi scan/connect) use
         * PIT ticks for their deadlines and need USB/keyboard interrupts to
         * continue being delivered.  The syscall gate is currently a trap
         * gate, but low-level paths can still leave IF cleared; explicitly
         * enabling it here makes the timeout/USB contract unambiguous.
         *
         * Do not enable preemption here: check_and_schedule() only switches
         * tasks for a user-mode trap frame, while a nested IRQ sees the
         * kernel-mode syscall frame.  We only allow the hardware IRQs to run
         * and restore the original interrupt state before returning.
         */
        __asm__ volatile("sti" ::: "memory");
        syscall_dispatch(tf);
        __asm__ volatile("cli" ::: "memory");
        return;
     }

    // 2. æ ¹æ®ä¸­æ–­å·å¤„ç†ä¸åŒç±»åž‹çš„ä¸­æ–­
    switch (tf->trapno) {
        case 0:  // é™¤æ³•é”™è¯¯
            // âš ï¸ ç§»é™¤æ‰€æœ‰printfè°ƒè¯•,é¿å…printfä¸­çš„é™¤æ³•å¯¼è‡´äºŒæ¬¡å¼‚å¸¸
            if ((tf->cs & 3) == 3)
                handle_divide_error(tf);
            else
                stop_on_kernel_exception(tf, "DIVIDE ERROR");
            break;
        case 8:  // DOUBLE FAULT
            {
                char line1[48];
                char line2[48];
                char line3[48];
                extern int snprintf(char *, unsigned int, const char *, ...);
                /* Keep the visible fault report on screen and never return. */
                snprintf(line1, sizeof(line1), "EIP: 0x%x", tf->eip);
                snprintf(line2, sizeof(line2), "ESP: 0x%x", tf->esp);
                snprintf(line3, sizeof(line3), "ERR: 0x%x", tf->err != 0xDEADBEEF ? tf->err : 0);
                vga_panic_screen("DOUBLE FAULT", line1, line2, line3);
                asm volatile("cli; hlt");
                for (;;) asm volatile("cli; hlt");
            }
        case 5:  // BOUNDå¼‚å¸¸ - æš‚æ—¶ä¸å¤„ç†ï¼Œç›´æŽ¥ç»ˆæ­¢ä»»åŠ¡
            // âš ï¸ BOUNDå¼‚å¸¸å¯èƒ½æ˜¯ä¼ªè£…çš„é¡µé”™è¯¯ï¼Œç›´æŽ¥ç»ˆæ­¢
            {
                printf("[BOUND] BOUND exception at EIP=0x%x\n", tf->eip);
                extern task_t* current_task[];
                extern uint8_t logical_cpu_id(void);
                task_t* cur = current_task[logical_cpu_id()];
                if (cur && cur->user_stack != 0) {
                    // ç”¨æˆ·ä»»åŠ¡ï¼Œç»ˆæ­¢å®ƒ
                    extern void do_exit(int);
                    do_exit(-1);
                } else {
                    // å†…æ ¸ä»»åŠ¡ï¼Œä¸åº”è¯¥å‘ç”Ÿ
                    stop_on_kernel_exception(tf, "BOUND RANGE EXCEPTION");
                }
            }
            break;
        case 14: // é¡µé”™è¯?
            // é¡µé”™è¯¯çš„erråŒ…å«è¯¦ç»†ä¿¡æ¯ï¼ˆå¦‚è¯»å†™ã€å­˜åœ¨ä½ç­‰ï¼‰
            handle_page_fault(tf);
            break;
        case 32: // æ—¶é’Ÿä¸­æ–­ï¼ˆIRQ0ï¼?
            handle_timer_interrupt(tf);
            // æ—¶é’Ÿä¸­æ–­åªè®¾ç½?need_resched æ ‡å¿—
            // å®žé™…è°ƒåº¦ç”?interrupt_exit åœ¨è¿”å›žç”¨æˆ·æ€å‰æ‰§è¡Œ
            send_eoi(0);  // å‘é€EOI
            break;
       case T_IRQ0 + IRQ_SYS_BLOCK:

            
            sys_block(tf);
            lapiceoi();
            break;
        case 33:
        case 66: {
            handle_keyboard_interrupt(tf);
            // é”®ç›˜ä¸­æ–­ï¼ˆIRQ1ï¼?
            /* Keyboard IRQ can arrive through the legacy PIC during early
             * boot or through the IOAPIC later; acknowledge both paths. */
            send_eoi(1);
            lapiceoi();
            break;
        }
        // PS/2 mouse interrupt (IRQ12 â†?trap 44)
        case T_IRQ0 + 12:
            extern void ps2mouse_handler(void);
            ps2mouse_handler();
            lapiceoi();
            break;
        // EHCI interrupt handler removed â€?IOAPIC not configured for USB IRQ
        /* case T_IRQ0 + 16 ... T_IRQ0 + 23: ehci_intr_handler(); */
        // WiFi ä¸­æ–­å·²ç¦ç”?
        /* case T_IRQ0 + 16: case T_IRQ0 + 17: case T_IRQ0 + 18: case T_IRQ0 + 19:
           case T_IRQ0 + 20: case T_IRQ0 + 21: case T_IRQ0 + 22: case T_IRQ0 + 23:
        {
            extern void atheros_interrupt_handler(void);
            atheros_interrupt_handler();
            lapiceoi();
            break;
        } */

        // ðŸ”¥ E1000 ç½‘å¡ä¸­æ–­ï¼ˆå¸¸è§?IRQ: 5, 9, 10, 11, 36ï¼?
        case 43: //qemu ä¸“ç”¨
        case 36:  // trapno 36 = IRQ 4
        {
            //printf(">>> got vector 36 from LAPIC (IRQ 4)!\n");
            extern void e1000_isr(void);
            e1000_isr();
            lapiceoi();
            break;
        }
        
        // ... å…¶ä»–ä¸­æ–­ç±»åž‹ ...
        case T_SIMDERR: // 19 - SIMD Floating-Point Exception
        case 16: { // x87 FPU Error
            // ðŸ”¥ å®Œå…¨é™é»˜å¤„ç† - ä¸æ‰“å°ä»»ä½•ä¿¡æ?
            __asm__ volatile("fnclex");
            //tf->eip += 12;  // è·³è¿‡ lea (7) + call (5)
            // ä¸è°ƒç”?printfï¼Œé¿å…é€’å½’å¼‚å¸¸
            break;
        }
        case 13: { // GP Fault - æ‰“å°è°ƒè¯•ä¿¡æ¯
            // âš ï¸âš ï¸âš ï¸ æš‚æ—¶ç¦ç”¨ GP Fault è°ƒè¯•æ‰“å°ï¼?
            // printf("\n=== GP Fault ===\n");
            // printf("EIP=0x%x CS=0x%x\n", tf->eip, tf->cs);
            // printf("EAX=0x%x EBX=0x%x ECX=0x%x EDX=0x%x\n", tf->eax, tf->ebx, tf->ecx, tf->edx);
            // printf("ESI=0x%x EDI=0x%x EBP=0x%x ESP=0x%x\n", tf->esi, tf->edi, tf->ebp, tf->esp);
            // printf("DS=0x%x ES=0x%x FS=0x%x GS=0x%x\n", tf->ds, tf->es, tf->fs, tf->gs);
            // printf("EFLAGS=0x%x\n", tf->eflags);
            // printf("trapno=%d err=0x%x\n", tf->trapno, tf->err);
            // printf("CR2=0x%x (è™½ç„¶GP Faulté€šå¸¸ä¸ç”¨CR2,ä½†æ‰“å°å‡ºæ¥çœ‹çœ?\n", cr2);
            // ... (æ‰€æœ‰å…¶ä»?printf)

            // åœæ­¢ç³»ç»Ÿ,é¿å…æ— é™å¾ªçŽ¯
            stop_on_kernel_exception(tf, "GENERAL PROTECTION FAULT");
        }
        case T_IRQ0 + 9:
        case T_IRQ0 + 10:
            lapiceoi();
            break;
        default:
            if (tf->trapno < 32) {
                stop_on_kernel_exception(tf, "UNHANDLED CPU EXCEPTION");
            }
            // æ•èŽ·æ‰€æœ‰æœªå¤„ç†çš„å¼‚å¸?
            // âš ï¸âš ï¸âš ï¸ ä¸èƒ½åœ¨ä¸­æ–­å¤„ç†ç¨‹åºä¸­ä½¿ç”¨ printfï¼?
            // printf ä¼šç ´åæ®µå¯„å­˜å™¨ï¼Œå¯¼è‡´ç³»ç»Ÿå´©æºƒ
            #ifdef DEBUG_IRQ_PRINT
            printf("[do_irq_handler] [TRAP] Unhandled trap: trapno=%d, eip=0x%x, err=0x%x\n",
                   tf->trapno, tf->eip, tf->err);
            #endif
            // å¤–éƒ¨ä¸­æ–­éœ€è¦å‘é€EOIï¼Œé¿å…é˜»å¡?
            if (tf->trapno >= 32 && tf->trapno <= 47) {
                send_eoi(tf->trapno - 32);
            }
            break;
    }
    
}


/*
//PAGEBREAK: 41
void
trap(struct trapframe *tf)
{
  if(tf->trapno == T_SYSCALL){
    if(myproc()->killed)
      exit();
    myproc()->tf = tf;
    syscall();
    if(myproc()->killed)
      exit();
    return;
  }

  switch(tf->trapno){
  case T_IRQ0 + IRQ_TIMER:
    // âœ?Enable Local APIC Timer for scheduling (IH-005)
    // Increment tick counter and trigger scheduling when needed
    if(cpu_id() == 0){
      //acquire(&tickslock);
      ticks++;
      //wakeup(&ticks);
      //release(&tickslock);
    }
    lapiceoi();
    break;
    // if(cpu_id() == 0){
    //   //acquire(&tickslock);
    //   ticks++;
    //   wakeup(&ticks);
    //   //release(&tickslock);
    // }
    // lapiceoi();
    // break;
  case T_IRQ0 + IRQ_IDE:
    ideintr();
    lapiceoi();
    break;
  case T_IRQ0 + IRQ_IDE+1:
    // Bochs generates spurious IDE1 interrupts.
    break;
  case T_IRQ0 + IRQ_KBD:
    kbdintr();
    lapiceoi();
    break;
  case T_IRQ0 + IRQ_COM1:
    uartintr();
    lapiceoi();
    break;
  case T_IRQ0 + 7:
  case T_IRQ0 + IRQ_SPURIOUS:
    printf("cpu%d: spurious interrupt at %x:%x\n",
            cpuid(), tf->cs, tf->eip);
    lapiceoi();
    break;
  

  //PAGEBREAK: 13
  default:
    if(myproc() == 0 || (tf->cs&3) == 0){
      // In kernel, it must be our mistake.
      printf("unexpected trap %d from cpu %d eip %x (cr2=0x%x)\n",
              tf->trapno, cpuid(), tf->eip, rcr2());
      //panic("trap");
    }
    // In user space, assume process misbehaved.
    printf("pid %d %s: trap %d err %d on cpu %d "
            "eip 0x%x addr 0x%x--kill proc\n",
            myproc()->pid, myproc()->name, tf->trapno,
            tf->err, cpuid(), tf->eip, rcr2());
    myproc()->killed = 1; 
  }

  // Force process exit if it has been killed and is in user space.
  // (If it is still executing in the kernel, let it keep running
  // until it gets to the regular system call return.)
  if(myproc() && myproc()->killed && (tf->cs&3) == DPL_USER)
    exit();

  // Force process to give up CPU on clock tick.
  // If interrupts were on while locks held, would need to check nlock.
  if(myproc() && myproc()->state == RUNNING &&
     tf->trapno == T_IRQ0+IRQ_TIMER)
    yield();

  // Check if the process has been killed since we yielded
  if(myproc() && myproc()->killed && (tf->cs&3) == DPL_USER)
    exit();
}

*/

// ================================
// è°ƒè¯•å‡½æ•°ï¼šç”¨äº?interrupt_exit
// ================================

extern void debug_print_interrupt_exit_entry(uint32_t esp) {
    printf("[interrupt_exit] ENTRY: ESP=0x%x\n", esp);
    printf("[interrupt_exit] Dumping trapframe at ESP:\n");

    // è¯»å– trapframe çš„å…³é”®å­—æ®?
    uint32_t *tf = (uint32_t *)esp;
    printf("  edi=0x%x, esi=0x%x, ebp=0x%x\n", tf[0], tf[1], tf[2]);
    printf("  ebx=0x%x, edx=0x%x, ecx=0x%x, eax=0x%x\n", tf[4], tf[5], tf[6], tf[7]);
    printf("  gs=0x%x, fs=0x%x, es=0x%x, ds=0x%x\n", tf[8], tf[9], tf[10], tf[11]);
    printf("  trapno=%d, err=%d\n", tf[13], tf[12]);
    printf("  eip=0x%x, cs=0x%x, eflags=0x%x\n", tf[14], tf[15], tf[16]);
    printf("  esp=0x%x, ss=0x%x\n", tf[17], tf[18]);
}

extern void debug_print_before_schedule(uint32_t esp) {
    printf("[interrupt_exit] Before call schedule: ESP=0x%x\n", esp);
    printf("[interrupt_exit] need_resched=%d\n", need_resched);
}

extern void debug_print_after_schedule(uint32_t esp) {
    printf("[interrupt_exit] After schedule returned: ESP=0x%x\n", esp);
    printf("[interrupt_exit] âš ï¸ WARNING: Stack may have changed!\n");

    // è¯»å–æ–°çš„ trapframe
    uint32_t *tf = (uint32_t *)esp;
    printf("  New trapframe: edi=0x%x, esi=0x%x, ebp=0x%x\n", tf[0], tf[1], tf[2]);
    printf("  eip=0x%x, cs=0x%x, eflags=0x%x\n", tf[14], tf[15], tf[16]);
}

extern void debug_print_before_restore_regs(uint32_t esp) {
    printf("[interrupt_exit] Before restore regs: ESP=0x%x\n", esp);
}

extern void debug_print_after_restore_regs(uint32_t esp) {
    printf("[interrupt_exit] After restore regs: ESP=0x%x\n", esp);
    printf("[interrupt_exit] About to check CS and iret...\n");

    // è¯»å– CS (ESP+4)
    uint32_t *eip_ptr = (uint32_t *)esp;
    uint32_t cs = *(uint32_t *)((uint8_t *)eip_ptr + 4);
    printf("  CS at ESP+4: 0x%x (RPL=%d)\n", cs, cs & 3);
}

// ================================
// è°ƒè¯•å‡½æ•°ï¼šç”¨äº?trap_entry
// ================================

extern void debug_print_trap_entry(uint32_t marker) {
    if (marker == 0xDEAD0001) {
        printf("[trap_entry] ========== IRQ ENTRY (USER MODE) ==========\n");
    } else if (marker == 0xDEAD0000) {
        printf("[trap_entry] ========== IRQ ENTRY (KERNEL MODE) ==========\n");
    } else {
        printf("[trap_entry] ========== IRQ ENTRY (UNKNOWN MARKER: 0x%x) ==========\n", marker);
    }
}
