// proc/new.c - 进程创建与初始化 (init_task / task_load / 用户页表准备)
// 代码从 task.c 移入，行为保持不变。
#include "types.h"
#include "task.h"
#include "lapic.h"
#include "sched.h"
#include "interrupt.h"
#include "mm.h"
#include "highmem_mapping.h"
#include "userboot.h"
#include "printf.h"
#include "kmalloc.h"
#include "string.h"

/* 以下全局变量定义在 task.c 中 */
extern task_t* current_task[];
extern task_t* task_list[];
extern task_t* combined_task_list;
extern uint32_t nextid;
extern uint32_t task_count;
extern uint32_t task_total_count;


struct task_t* init_task(bool with_ustack)
{

        //initlock(&tasklocks.lock, "task");
        //tasklocks.locking = 1;

	printf("task init\n");
	task_t* init = task_load("task init", 0, with_ustack);
	if (!init) {
		printf("task init missing or invalid!\n");
	}
        // ⚠️ 关键修复：设置 current_task，这样 start_task 可以找到第一个任务
//         current_task[logical_cpu_id()]=init;
        task_total_count++;
        return init;
}

/* 用户任务主函数 */
void user_task_main(struct task_t* th) {
    printf("[user_task_main] START: th=0x%x\n", th);
    printf("User task started (task=0x%x)\n", th);

    // 准备用户页表和加载模块
    printf("[user_task_main] Calling task_prepare_pde for th=0x%x\n", th);
    task_prepare_pde(th);  // 传递任务指针！

    printf("[user_task_main] Initialization complete, returning to scheduler\n");

    // 返回到调度器，调度器会决定何时跳转到用户态
    // 注意：不要在这里调用 task_to_user_mode_with_task
    // 因为调用后 iret 会直接返回用户态，不应该再回到这里
}

// 返回一个新页（页对齐），既给你物理地址也给你虚拟地址
typedef struct {
    uint32_t *phys;  // 物理地址 (给 CR3 / PDE 用)
    uint32_t *virt;  // 内核虚拟地址 (给 memset / 访问用)
} page_t;

page_t alloc_page_table_() {
    page_t pg;
    uint32_t phys = pmm_alloc_page();           // 物理地址
    pg.phys = (uint32_t*)phys;

    // 确保这个物理页在内核页目录中有映射（按需映射）
    uint32_t virt_addr = (uint32_t)phys_to_virt(phys);
    uint32_t kernel_pd_index = virt_addr >> 22;
    uint32_t kernel_pt_index = (virt_addr >> 12) & 0x3FF;

    // 检查内核页目录是否有对应的页表
    extern uint32_t pd[];
    if (!(pd[kernel_pd_index] & PAGE_PRESENT)) {
        // 内核页目录也没有页表，需要创建一个
        printf("[alloc_page_table_] Creating kernel page table for pd_idx=%u\n", kernel_pd_index);
        // 直接在内核页目录中创建映射
        // 使用 map_4k_page() 来创建页表
        extern void map_4k_page(uint32_t, uint32_t, uint32_t);
        map_4k_page(phys, virt_addr, 0x3);
    } else {
        // 页表存在，检查具体的页映射
        uint32_t *kernel_pt = (uint32_t*)phys_to_virt(pd[kernel_pd_index] & ~0xFFF);
        if (!(kernel_pt[kernel_pt_index] & PAGE_PRESENT)) {
            // 为内核创建这个物理页的映射
            printf("[alloc_page_table_] Mapping phys=0x%x to kernel space at 0x%x\n", phys, virt_addr);
            kernel_pt[kernel_pt_index] = phys | 0x3;
            // 刷新 TLB
            __asm__ volatile ("invlpg (%0)" : : "r" (virt_addr) : "memory");
        }
    }

    pg.virt = (uint32_t*)virt_addr;  // 转换到内核虚拟地址
    printf("[alloc_page_table_] Before memset: pg.virt=0x%x, phys=0x%x\n", pg.virt, phys);
    memset(pg.virt, 0, PAGE_SIZE);
    printf("[alloc_page_table_] After memset succeeded\n");
    return pg;
}
void copy_kernel_mappings_to_pd(uint32_t *pd_user) {
    printf("[copy_kernel_mappings_to_pd] START: pd_user=0x%x\n", (uint32_t)pd_user);

    // ⚠️⚠️⚠️ 关键修复：使用固定的内核页目录，而不是从当前 CR3 读取
    // 原因：fork() 中当前 CR3 可能是父进程的 CR3，不是内核 CR3
    extern uint32_t kernel_page_directory_phys;
    uint32_t *pd_kernel = (uint32_t*)phys_to_virt(kernel_page_directory_phys);

    printf("[copy_kernel_mappings_to_pd] kernel PD phys=0x%x, pd_kernel=0x%x\n",
           kernel_page_directory_phys, (uint32_t)pd_kernel);

    // kernel occupies PDE indexes 768..1023 (0xC0000000 >> 22 == 768)
    int mapped_count = 0;
    for (int i = 768; i < 1024; ++i) {
        uint32_t entry = pd_kernel[i];

        // ⚠️⚠️⚠️ 关键修复：如果 pd_user[i] 已经存在，不要覆盖！
        // fork() 中可能已经为子进程设置了特殊的内核映射（如 PD[777]）
        if (pd_user[i] & PAGE_PRESENT) {
            printf("[copy_kernel_mappings_to_pd] Skipping pd[%u] (already present: 0x%x)\n",
                   i, pd_user[i]);
            continue;
        }

        // 如果原来 pd_kernel[i] 为 0，就跳过
        if ((entry & PAGE_PRESENT) == 0) {
            pd_user[i] = 0;
            continue;
        }

        // ⚠️⚠️⚠️ 关键修复：原样复制内核 PDE，不要修改权限位！
        // 不要设置 PDE_USER，内核页必须保持 U=0（内核态专用）
        pd_user[i] = entry;

        mapped_count++;
        if (mapped_count <= 5) {
            printf("[copy_kernel_mappings_to_pd] Copied pd[%u]=0x%x -> pd_user[%u]=0x%x\n",
                   i, entry, i, pd_user[i]);
        }
    }
    printf("[copy_kernel_mappings_to_pd] DONE: copied %u kernel mappings\n", mapped_count);
}

#define PHYS_VIDEO 0xB8000
#define VIRT_USER_VIDEO 0xB8000

void task_prepare_pde(struct task_t *task){
       printf("[task_prepare_pde] START for task=0x%x\n", task);
       extern uint32_t kernel_page_directory_phys;

       uint32_t user_pd_phys = pmm_alloc_page();
       if (!user_pd_phys) {
           printf("[task_prepare_pde] ERROR: cannot allocate page directory\n");
           return;
       }
       uint32_t *user_pd = (uint32_t *)map_highmem_physical(user_pd_phys, PAGE_SIZE, 0x3);
       if (!user_pd) {
           pmm_free_page(user_pd_phys);
           printf("[task_prepare_pde] ERROR: cannot map page directory phys=0x%x\n", user_pd_phys);
           return;
       }
       uint32_t *kernel_pd = (uint32_t *)phys_to_virt(kernel_page_directory_phys);
       memset(user_pd, 0, PAGE_SIZE);

       /* Share only supervisor mappings in the kernel half. User mappings
        * below KERNEL_BASE are constructed independently by the ELF loader. */
       for (uint32_t i = 768; i < 1024; ++i) {
           user_pd[i] = kernel_pd[i] & ~0x4u;
       }
       /* Keep a supervisor-only identity mapping for the kernel's early
        * physical page-table accessors.  User ELF/stack mappings below 3GB
        * are built separately and never inherit this low mapping. */
       user_pd[0] = kernel_pd[0] & ~0x4u;
       task->pde = (uint32_t *)user_pd_phys;
       task->cr3 = (uint32_t *)user_pd_phys;
       task->directory = task->cr3;

       printf("[task_prepare_pde] private user CR3=0x%x; shared supervisor kernel mappings\n",
              (uint32_t)task->cr3);

       printf("[task_prepare_pde] Calling load_module_to_user...\n");
       load_module_to_user(task, user_pd);
       printf("[task_prepare_pde] load_module_to_user returned, checking EIP...\n");

       /* Recover the initial instruction pointer from the task metadata if
        * a high-memory mapping operation disturbed the prebuilt frame. */
       if (task->tf && task->tf->eip == 0 && task->entry != 0) {
           task->tf->eip = task->entry;
           task->tf->cs = 0x1B;
           task->tf->ds = task->tf->es = task->tf->fs = task->tf->gs = task->tf->ss = 0x23;
           task->tf->eflags = 0x202;
           printf("[task_prepare_pde] Restored trapframe EIP from task entry=0x%x\n",
                  task->entry);
       }

       /* map_highmem_physical() may allocate new kernel page tables while
        * loading the module.  Refresh the shared supervisor half after all
        * loader activity so the first CR3 switch keeps the highmem window. */
       for (uint32_t i = 768; i < 1024; ++i) {
           uint32_t user_bit = user_pd[i] & PAGE_USER;
           user_pd[i] = (kernel_pd[i] & ~PAGE_USER) | user_bit;
       }

       /* Verify the two user mappings before the first CR3 switch.  This
        * catches a malformed PDE/PTE while all page-table pages are still
        * reachable through the kernel's temporary mapping window. */
       {
           uint32_t code_pd_index = 0x08000000u >> 22;
           uint32_t stack_pd_index = 0xBFFFE000u >> 22;
           uint32_t code_pde = user_pd[code_pd_index];
           uint32_t stack_pde = user_pd[stack_pd_index];
           uint32_t code_pte = 0;
           uint32_t stack_pte = 0;
           if (code_pde & PAGE_PRESENT) {
               uint32_t *pt = (uint32_t *)map_highmem_physical(code_pde & ~0xfffu, PAGE_SIZE, 0x3);
               if (pt) code_pte = pt[(0x08000000u >> 12) & 0x3ffu];
           }
           if (stack_pde & PAGE_PRESENT) {
               uint32_t *pt = (uint32_t *)map_highmem_physical(stack_pde & ~0xfffu, PAGE_SIZE, 0x3);
               if (pt) stack_pte = pt[(0xBFFFE000u >> 12) & 0x3ffu];
           }
           printf("[vm-check] cr3=0x%x code pd[%u]=0x%x pte=0x%x stack pd[%u]=0x%x pte=0x%x kernel pd[768]=0x%x\n",
                  user_pd_phys, code_pd_index, code_pde, code_pte,
                  stack_pd_index, stack_pde, stack_pte, user_pd[768]);
       }

       printf("[task_prepare_pde] task->tf=0x%x, task->tf->eip=0x%x\n",
              (uint32_t)task->tf, task->tf ? task->tf->eip : 0);

       // 验证 trapframe 的关键字段
       if (task->tf) {
           printf("[task_prepare_pde] Verifying trapframe:\n");
           printf("  eip=0x%x, cs=0x%x, eflags=0x%x, esp=0x%x\n",
                  task->tf->eip, task->tf->cs, task->tf->eflags, task->tf->esp);

           // 🔥 检查 EIP 是否为 0（说明用户模块加载失败）
           if (task->tf->eip == 0) {
               printf("[task_prepare_pde] ERROR: EIP is 0! User module failed to load!\n");
               printf("[task_prepare_pde] Cannot enter user mode with EIP=0, system halted.\n");
               printf("[task_prepare_pde] Please check if the user module is a valid ELF file.\n");
               while(1) {
                   asm volatile("hlt");
               }
           }
       }

       // ⚠️⚠️⚠️ 用户栈已经在 load_module_to_user 中映射了（16页 = 64KB）
       // 不要在这里重复映射，否则可能会覆盖之前的映射
       printf("[task_prepare_pde] User stack already mapped by load_module_to_user (16 pages = 64KB)\n");
       printf("[task_prepare_pde] User stack VA range: 0x%x - 0x%x\n",
              VIRT_USER_STACK_TOP - 16*PAGE_SIZE, VIRT_USER_STACK_TOP);

       // ⚠️⚠️⚠️ 关键修复：不要覆盖 tf->esp！
       // 原因：load_module_to_user 已经按照Linux ABI标准设置了正确的ESP
       //      ESP应该指向argc（栈顶下方4字节），而不是栈顶
       // 如果覆盖为VIRT_USER_STACK_TOP，会导致：
       //   1. 用户程序访问[ESP]时得到未初始化的垃圾数据
       //   2. C运行时代码解引用这个垃圾指针 -> NULL-0x18崩溃
       //
       // 正确的ABI布局（由load_module_to_user设置）：
       //   [ESP] = argc (0)
       //   [ESP+4] = argv[0] (NULL)
       //   [ESP+8] = argv[1] (NULL)
       //   ...
       printf("[task_prepare_pde] Keeping tf->esp=0x%x (set by load_module_to_user)\n",
              task->tf->esp);
       printf("[task_prepare_pde] This ESP points to argc, following Linux ABI standard\n");

       //printf("[task_load] user stack mapped at 0x%x (PA=0x%x)\n",VIRT_USER_STACK_TOP - PAGE_SIZE, task->user_stack);
       //iframe=(struct trapframe *)(task->tf);
       // 不要在这里切换 CR3，否则后续的 printf 和其他内核操作会失败
       // CR3 将在 task_to_user_mode 中切换
       //asm volatile("movl %%eax, %%cr3\n" ::"a"(task->pde));

       // ⚠️ 不要在这里映射 VGA！原因：
       // 1. task->pde 是物理地址，需要先切换 CR3 才能访问
       // 2. 用户页目录的物理地址还没有被映射到内核虚拟地址空间
       // 3. VGA 映射应该在 load_module_to_user 中完成（如果需要的话）
       // map_page(task->pde, VIRT_USER_VIDEO, PHYS_VIDEO, PTE_P | PTE_W | PTE_U);

}

/* 读取当前 CR3。原 task.c 中只有 extern 声明、从未定义，移入时补上实现。 */
uint32_t read_cr3(void) {
    uint32_t cr3;
    __asm__ volatile("movl %%cr3, %0" : "=r"(cr3));
    return cr3;
}

task_t* task_load(const char* fullpath, pid_t parent_pid, bool with_ustack)
{
        // 使用 kmalloc_early 替代伙伴系统来分配任务结构体
        // 理由：kmalloc_early 分配的内存地址固定，不会产生高内存地址的问题
        // 从而避免了 map_highmem_physical 映射失败导致的系统崩溃
        /* task_t lives at the low end and the kernel stack grows down from
         * the high end of the same allocation. */
        task_t* newtask =(task_t*)kmalloc_early(KSTACK_SIZE);//phys_to_virt(pmm_alloc_page());//

        if (!newtask) {
            printf("Out of memory starting new taskess\n");
            return NULL;
        }
        memset(newtask, 0, KSTACK_SIZE);
        newtask->tty_id = -1;

        // 任务结构体放在页首
        // 只在第一次创建用户任务时设置全局 th_u
        if (th_u == NULL) {
            th_u = newtask;
        }
        // trapframe 紧随其后
        //newtask->tf = (struct trapframe*)(newtask + 1);

        // 栈放在页尾（从高地址往下长）
        // 注意: kmalloc_early 返回的是内核虚拟地址
        newtask->kstack = (uint32_t*)((uint8_t*)newtask + KSTACK_SIZE);

        // ⚠️ kstack 已经指向页末尾（栈顶），所以 esp0 = kstack
        // 在用户态→内核态切换时，CPU会使用这个地址作为内核栈指针
        newtask->esp0 = (uint32_t)newtask->kstack;

        // ⚠️⚠️⚠️ 关键修复：esp 应该指向栈顶下方，为 trapframe 预留空间
        // 原因：当用户任务被中断时，CPU 会从 esp0 开始压栈（创建 trapframe）
        //      如果 esp == esp0，调度器切换时会破坏 trapframe
        //
        // 正确的布局（从高地址到低地址）：
        //   [栈顶/esp0] <-- CPU 从这里开始压栈（中断时）
        //   [trapframe (76 字节)] <-- CPU 压入
        //   [esp 指向这里] <-- 调度器使用
        newtask->esp = (uint32_t)newtask->kstack - sizeof(struct trapframe);

        // ⚠️⚠️⚠️ 初始化 has_run_user = 0，表示还未进入过用户态
        newtask->has_run_user = 0;

        // 🔥 trapframe 在栈顶下方（必须先赋值再打印！）
        newtask->tf = (struct trapframe *)((uint8_t*)newtask->kstack - sizeof(struct trapframe));

        // 调试: 输出内存布局关系
        printf("[init_task] task=0x%x\n", (uint32_t)newtask);
        printf("[init_task] kstack=0x%x\n", (uint32_t)newtask->kstack);
        printf("[init_task] esp0=0x%x\n", (uint32_t)newtask->esp0);
        printf("[init_task] tf=0x%x (kstack - %d)\n",
               (uint32_t)newtask->tf, sizeof(struct trapframe));
        printf("[init_task] sizeof(trapframe)=%d\n", sizeof(struct trapframe));
        printf("[init_task] kernel stack allocation=%d bytes, usable=%d bytes\n",
               KSTACK_SIZE, KSTACK_SIZE - (int)sizeof(task_t));
        printf("[init_task] Memory layout: [task at allocation start] [tf at kstack-%d] [kstack at allocation end]\n",
               sizeof(struct trapframe));
	newtask->waitpid = 0;
	newtask->name = "task_";//strdup(fsi->filename);
	newtask->pid = nextid++;
	newtask->directory = "";//strdup(fullpath);
	newtask->csd = "csd";//strdup(csd);
	newtask->size = 4096;//fsi->size;  4k

        newtask->pde = pd;//copy_pde(newtask);

        // 关键修复：初始化 cr3 字段为 0（表示未初始化）
        // 用户任务的 cr3 会在 task_prepare_pde() 中设置
        // 内核任务使用全局 pd 的物理地址
        newtask->cr3 = NULL;

        if (!with_ustack) {
            // 内核任务：使用内核页目录
            extern uint32_t read_cr3(void);
            newtask->cr3 = (uint32_t*)read_cr3();
            printf("[task_load] kernel task: cr3=0x%x (from current CR3)\n", (uint32_t)newtask->cr3);
        } else {
            printf("[task_load] user task: cr3=NULL (will be set by task_prepare_pde)\n");
        }

	newtask->start_time = (time_t)2025;//time(NULL);
	//newtask->state = PS_RUNNING;
	newtask->ppid = parent_pid;
	newtask->cpu = logical_cpu_id();
	newtask->check_idle = NULL;
        newtask->load_weight = calculate_weight(0);//(nice_value);
        
        if (with_ustack) {
          // 分配物理页作为用户栈
          uint32_t stack_pa = pmm_alloc_page();
          if (!stack_pa) {
             printf("Failed to allocate user stack\n");
             return NULL;
          }
          newtask->user_stack=stack_pa;

          
        }

	
	//acquire(&tasklocks.lock);
	//acquire(&task_lock[newtask->cpu]);
	if (task_list[newtask->cpu] == NULL) {
		/* First taskess */
		task_list[newtask->cpu] = newtask;
		newtask->next = NULL;
		newtask->prev = NULL;
	} else {
		/* Any other tasks */
		newtask->next = task_list[newtask->cpu];
		newtask->prev = NULL;
		task_list[newtask->cpu]->prev = newtask;
		task_list[newtask->cpu] = newtask;
	}
	if (combined_task_list == NULL) {
		/* First taskess */
		combined_task_list = newtask;
		newtask->next = NULL;
		newtask->prev = NULL;
	} else {
		/* Any other taskess */
		newtask->next = combined_task_list;
		newtask->prev = NULL;
		combined_task_list->prev = newtask;
		combined_task_list = newtask;
	}
	// No current task? Make it the only task.
	if (current_task[newtask->cpu] == NULL) {
		current_task[newtask->cpu] = task_list[newtask->cpu];
	}

	task_count++;
	//release(&tasklocks.lock);
	//release(&task_lock[newtask->cpu]);

        llist_init_head(&newtask->sleep.sleepers);
        if (llist_empty(&sched_sleep)) {
            llist_append(&sched_sleep, &newtask->sleep.sleepers);
        }
        llist_init_head(&newtask->sched_node);

        if (llist_empty(&sched_root)) {
            llist_append(&sched_root, &newtask->sched_node);
            newtask->sched_node->next=&sched_root;
        }else{
            llist_append(&sched_root, &newtask->sched_node);
            newtask->sched_node->next=&sched_root;
        }
	return newtask;
}
