// proc/exec.c - execv 系统调用实现 (加载 ELF 替换当前进程映像)
// 代码从 syscall.c 的 SYS_EXECV 分支移入，行为保持不变。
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


int do_execv(const char *path, struct trapframe *tf)
{
        // execv(path, argv) ????????????ELF ?????????
        printf("[execv] path=0x%x\n", (uint32_t)path);

        // ---- 1. ???????????????????????????----
        char kpath[256];
        {
            uint32_t str_virt = (uint32_t)path;
            if (str_virt >= 0xC0000000) {
                int i = 0;
                while (i < 255 && path[i]) kpath[i] = path[i], i++;
                kpath[i] = '\0';
            } else {
                uint32_t *pd_virt = (uint32_t*)phys_to_virt(kernel_page_directory_phys);
                uint32_t pd_idx = (str_virt >> 22) & 0x3FF;
                uint32_t pt_idx = (str_virt >> 12) & 0x3FF;
                uint32_t page_off = str_virt & 0xFFF;
                uint32_t pde_entry = pd_virt[pd_idx];

                if (!(pde_entry & 0x1)) { return -1; }
                uint32_t pt_phys = pde_entry & ~0xFFF;
                uint32_t *pt_virt = (uint32_t*)map_highmem_physical(pt_phys, 4096, 0);
                if (!pt_virt) { return -1; }
                uint32_t pte = pt_virt[pt_idx];
                if (!(pte & 0x1)) { return -1; }
                uint32_t phys_page = pte & ~0xFFF;
                uint8_t *user_page = (uint8_t*)map_highmem_physical(phys_page, 4096, 0);
                if (!user_page) { return -1; }
                int i;
                for (i = 0; i < 255; i++) {
                    kpath[i] = user_page[page_off + i];
                    if (!kpath[i]) break;
                }
                kpath[i] = '\0';
            }
        }
        printf("[execv] path='%s'\n", kpath);

        // ---- 2. ?????????????????????ELF ?????? ----
        struct file *fp = filp_open(kpath, 0);
        if (!fp) { printf("[execv] Cannot open '%s'\n", kpath); return -1; }
        printf("[execv] File opened, inode=%d\n", fp->f_inode->i_ino);

        uint32_t file_size = (uint32_t)filp_lseek(fp, 0, 2);
        filp_lseek(fp, 0, 0);
        if (file_size < 52 || file_size > 16*1024*1024) {
            printf("[execv] Bad file size %u\n", file_size);
            filp_close(fp); return -1;
        }

        uint8_t *elf_buf = (uint8_t*)kmalloc(file_size);
        if (!elf_buf) { filp_close(fp); return -1; }

        // ???????????????????????????(fork ????????????????????? ????????????????????? PD)
        uint32_t map_target_pd = kernel_page_directory_phys;
        {
            task_t *ct = current_task[logical_cpu_id()];
            if (ct && ct->cr3) {
                uint32_t c = (uint32_t)ct->cr3;
                if (c >= 0x1000) map_target_pd = c & ~0xFFF;
            }
        }
        printf("[execv] Using PD: 0x%x\n", map_target_pd);

        // ?????? kmalloc ????????????kmalloc ?????? phys_to_virt ???????????????8MB
        // identity ????????????????????????????????????
        {
            uint32_t buf_phys = (uint32_t)elf_buf - 0xC0000000;
            for (uint32_t off = 0; off < file_size; off += 4096) {
                map_page(map_target_pd,
                         (uint32_t)elf_buf + off,
                         buf_phys + off, 0x3);
            }
        }

        int total_read = 0;
        while (total_read < (int)file_size) {
            int n = filp_read(fp, (char*)elf_buf + total_read, file_size - total_read);
            if (n <= 0) break;
            total_read += n;
        }
        filp_close(fp);
        printf("[execv] Read %d bytes\n", total_read);

        if (total_read < 52) { kfree(elf_buf); return -1; }

        // ---- 3. ?????? ELF ----
        Elf32_Ehdr *eh = (Elf32_Ehdr *)elf_buf;
        if (eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' ||
            eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F') {
            printf("[execv] Not a valid ELF\n");
            kfree(elf_buf); return -1;
        }
        printf("[execv] ELF entry=0x%x phoff=%u phnum=%u\n",
               eh->e_entry, eh->e_phoff, eh->e_phnum);

        // ---- 5. ?????? PT_LOAD ???----
        {
            Elf32_Phdr *ph = (Elf32_Phdr *)(elf_buf + eh->e_phoff);
            for (int i = 0; i < eh->e_phnum; i++, ph++) {
                if (ph->p_type != 1) continue;
                uint32_t va = ph->p_vaddr, memsz = ph->p_memsz;
                uint32_t filesz = ph->p_filesz, file_off = ph->p_offset;
                printf("[execv] PT_LOAD va=0x%x memsz=0x%x filesz=0x%x\n", va, memsz, filesz);

                for (uint32_t off = 0; off < memsz; off += 4096) {
                    uint32_t dst_va = va + off;
                    uint32_t dst_pa = pmm_alloc_page();
                    if (!dst_pa) { kfree(elf_buf); goto execv_done; }

                    uint8_t *dst_virt = (dst_pa >= 0x800000) ?
                        (uint8_t*)map_highmem_physical(dst_pa, 4096, 0x3) :
                        (uint8_t*)phys_to_virt(dst_pa);
                    memset(dst_virt, 0, 4096);

                    if (off < filesz) {
                        uint32_t copy_sz = (off + 4096 > filesz) ? (filesz - off) : 4096;
                        memcpy(dst_virt, elf_buf + file_off + off, copy_sz);
                    }
                    map_page(map_target_pd, dst_va, dst_pa, 0x007);
                }
            }
            printf("[execv] ELF segments loaded\n");
        }

        // ---- 5. ???????????????(129 ??? 0xBFF7F000 - 0xBFFFFFFF) ---- (129 ??? 0xBFF7F000 - 0xBFFFFFFF) ----
        {
            for (int i = 0; i < 129; i++) {
                uint32_t sp = pmm_alloc_page();
                if (!sp) { kfree(elf_buf); goto execv_done; }
                uint32_t sva = 0xC0000000 - (i + 1) * 4096;
                map_page(map_target_pd, sva, sp, 0x007);
            }
            printf("[execv] Stack mapped\n");
        }

        // ---- 6b. ?????? trapframe ----
        {
            tf->eip     = eh->e_entry;
            tf->cs      = 0x1B;
            tf->ds      = 0x23;
            tf->es      = 0x23;
            tf->fs      = 0x23;
            tf->gs      = 0x23;
            tf->ss      = 0x23;
            tf->eflags  = 0x00000202;
            tf->esp     = 0xC0000000 - 64;
            tf->ebp     = 0;
            tf->eax     = 0;

            task_t *ct = current_task[logical_cpu_id()];
            if (ct) ct->user_stack = (uint32_t*)0xC0000000;

            printf("[execv] Done: eip=0x%x esp=0x%x entry=0x%x\n",
                   tf->eip, tf->esp, eh->e_entry);
        }

        kfree(elf_buf);
        return 0;

        execv_done:
        return -1;
}
