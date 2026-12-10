// proc/spawn.c - spawn 系统调用实现 (对标 Linux posix_spawn)
// 每次 spawn 新建独立任务+独立页目录，直接加载 ELF 程序，
// 挂起桌面（saved_desktop_*），程序退出后 do_exit 恢复桌面。
#include "types.h"
#include "task.h"
#include "interrupt.h"
#include "lapic.h"
#include "elf.h"
#include "fs.h"
#include "mm.h"
#include "highmem_mapping.h"
#include "string.h"
#include "printf.h"
#include "kmalloc.h"

extern task_t *current_task[];
extern uint32_t kernel_page_directory_phys;
extern void map_page(uint32_t pde_phys, uint32_t vaddr, uint32_t paddr, uint32_t flags);
extern int copy_from_user(void *dst_ptr, const void *src_ptr, uint32_t n);  /* 定义在 syscall.c */


int do_spawn(const char *spath, const char *sarg, struct trapframe *tf)
{
        // spawn(path, arg) ????????????????????????ELF
        printf("[spawn] path=0x%x arg=0x%x\n", (uint32_t)spath, (uint32_t)sarg);

        // 1. ????????????
        char skpath[256];
        if (!spath) { return -1; }
        copy_from_user(skpath, spath, sizeof(skpath) - 1);
        skpath[sizeof(skpath) - 1] = 0;
        printf("[spawn] path='%s'\n", skpath);

        // 2. ?????? & ?????? ELF
        struct file *sfp = filp_open(skpath, 0);
        if (!sfp) { printf("[spawn] open failed\n"); return -1; }
        uint32_t ssize = (uint32_t)filp_lseek(sfp, 0, 2); filp_lseek(sfp, 0, 0);
        if (ssize < 52 || ssize > 16*1024*1024) { filp_close(sfp); return -1; }
        uint8_t *self = (uint8_t*)kmalloc(ssize);
        if (!self) { filp_close(sfp); return -1; }
        // ?????? kmalloc ??????
        {
            uint32_t bp = (uint32_t)self - 0xC0000000;
            for (uint32_t o = 0; o < ssize; o += 4096)
                map_page(kernel_page_directory_phys, (uint32_t)self + o, bp + o, 0x3);
        }
        int sr = 0; while (sr < (int)ssize) { int n = filp_read(sfp, (char*)self + sr, ssize - sr); if (n <= 0) break; sr += n; }
        filp_close(sfp);
        if (sr < 52) { kfree(self); return -1; }

        // 3. ?????? ELF
        Elf32_Ehdr *seh = (Elf32_Ehdr *)self;
        if (seh->e_ident[0] != 0x7F || seh->e_ident[1] != 'E' || seh->e_ident[2] != 'L' || seh->e_ident[3] != 'F')
            { kfree(self); return -1; }

        // 4. 每次 spawn 都新建独立任务（不再复用单例 jvm_task）
        extern task_t *init_task(bool with_ustack);
        task_t *newt = init_task(true);
        if (!newt) { kfree(self); return -1; }
        newt->tty_id = current_task[logical_cpu_id()]
                     ? current_task[logical_cpu_id()]->tty_id : -1;

        // 4b. 为 spawn 任务创建独立页目录（对标 posix_spawn 的独立地址空间）：
        //     内核半区(768..1023)复制内核 PD，用户半区只装本程序。
        uint32_t spd_phys = pmm_alloc_page();
        if (!spd_phys) { kfree(self); return -1; }
        uint32_t *spd = (uint32_t *)map_highmem_physical(spd_phys, PAGE_SIZE, 0x3);
        if (!spd) { kfree(self); return -1; }
        memset(spd, 0, PAGE_SIZE);
        {
            uint32_t *kp = (uint32_t *)phys_to_virt(kernel_page_directory_phys);
            for (int i = 768; i < 1024; ++i)
                spd[i] = kp[i] & ~PAGE_USER;
        }

        // 5. ?????? PT_LOAD ????????? PD (JVM ?????????0xA0000000, ?????????
        Elf32_Phdr *sph = (Elf32_Phdr *)(self + seh->e_phoff);
        for (int i = 0; i < seh->e_phnum; i++, sph++) {
            if (sph->p_type != 1) continue;
            for (uint32_t o = 0; o < sph->p_memsz; o += 4096) {
                uint32_t dva = sph->p_vaddr + o;
                uint32_t dpa = pmm_alloc_page();
                if (!dpa) { kfree(self); goto spawn_done; }
                uint8_t *dv = (dpa >= 0x800000) ? (uint8_t*)map_highmem_physical(dpa, 4096, 0x3)
                                                : (uint8_t*)phys_to_virt(dpa);
                memset(dv, 0, 4096);
                if (o < sph->p_filesz) {
                    uint32_t cs = (o + 4096 > sph->p_filesz) ? (sph->p_filesz - o) : 4096;
                    memcpy(dv, self + sph->p_offset + o, cs);
                }
                map_page(spd_phys, dva, dpa, 0x007);
            }
        }

        // 6. ?????????(???????????? 0xBF800000, ???????????????0xC0000000)
        // 同时映射进内核 PD：内核构造参数时按用户 VA 直接写，
        // 与切换 CR3 前的行为保持一致。
        for (int i = 0; i < 16; i++) {
            uint32_t stp = pmm_alloc_page();
            if (!stp) { kfree(self); goto spawn_done; }
            map_page(spd_phys, 0xBF800000 - (i + 1) * 4096, stp, 0x007);
            map_page(kernel_page_directory_phys, 0xBF800000 - (i + 1) * 4096, stp, 0x007);
        }

        // 6b. ????????????????????????
        uint32_t user_esp = 0xBF800000 - 64;
        {
            // ??????????????????????????????
            char argbuf[128]; int alen = 0;
            if (sarg)
                copy_from_user(argbuf, sarg, sizeof(argbuf) - 1);
            else
                argbuf[0] = 0;
            argbuf[sizeof(argbuf) - 1] = 0;
            if (argbuf[0] == 0) {
                argbuf[0] = 'H';
                argbuf[1] = 'e';
                argbuf[2] = 'l';
                argbuf[3] = 'l';
                argbuf[4] = 'o';
                argbuf[5] = 0;
            }
            alen = 0;
            while (alen < 127 && argbuf[alen]) alen++;
            // ??????: [string\0][padding][NULL][ptr_to_string][1(argc)]
            uint32_t str_va = user_esp - ((alen + 1 + 3) / 4 * 4);
            uint32_t argv_va = str_va - 8;
            user_esp = argv_va - 12;
            // ?????????????????????
            for (int i = 0; i <= alen; i++) {
                ((char*)str_va)[i] = argbuf[i];
                // ????????????????????????
            }
            // ?????? argv ???argc
            *(uint32_t*)(argv_va + 0) = str_va;
            *(uint32_t*)(argv_va + 4) = 0;
            *(uint32_t*)(user_esp + 0) = 0;
            *(uint32_t*)(user_esp + 4) = 1;
            *(uint32_t*)(user_esp + 8) = argv_va;
            printf("[spawn] args: '%s' argv=0x%x argv0=0x%x esp=0x%x\n",
                   argbuf, argv_va, str_va, user_esp);
        }

        // 7. ?????? trapframe
        newt->tf->eip = seh->e_entry;
        newt->tf->cs = 0x1B; newt->tf->ds = 0x23; newt->tf->es = 0x23;
        newt->tf->fs = 0x23; newt->tf->gs = 0x23; newt->tf->ss = 0x23;
        newt->tf->eflags = 0x202;
        newt->tf->esp = user_esp;
        newt->tf->eax = 0; newt->tf->ebp = 0;
        newt->pde = (uint32_t*)spd_phys;
        newt->cr3 = (uint32_t*)spd_phys;
        newt->user_stack = (uint32_t*)1;  /* ????????????????????? ?????????*/

        // 8. ???????????????
        /* ELF ??????????????? kfree ?????????????????????????????? spawn ?????? */
        tf->eax = (int)newt->pid;
        extern struct trapframe *saved_desktop_tf;
        extern struct task_t *saved_desktop_task;
        saved_desktop_tf = tf;
        saved_desktop_task = current_task[logical_cpu_id()];
        extern void task_to_user_mode_with_task_wrapper(struct task_t*);
        task_to_user_mode_with_task_wrapper(newt);
        /* ?????????*/
        return (int)newt->pid;  /* unreachable */
        spawn_done:
        return -1;
}
