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
#include "page.h"

extern task_t *current_task[];
extern uint32_t kernel_page_directory_phys;
extern void map_page(uint32_t pde_phys, uint32_t vaddr, uint32_t paddr, uint32_t flags);

/* Copy a bounded string from the calling task's address space.  During
 * execve the active CR3 is the child's private page directory, not the
 * kernel's boot page directory. */
static int copy_exec_path(char *dst, uint32_t dst_size, const char *src,
                          uint32_t user_pd_phys)
{
    if (!dst || dst_size == 0 || !src || user_pd_phys == 0)
        return -1;

    uint32_t src_addr = (uint32_t)src;
    if (src_addr >= 0xC0000000u) {
        for (uint32_t i = 0; i < dst_size; ++i) {
            dst[i] = ((const char *)src_addr)[i];
            if (dst[i] == '\0') return 0;
        }
        dst[dst_size - 1] = '\0';
        return -1;
    }

    uint32_t *pd = (uint32_t *)map_highmem_physical(
        user_pd_phys & ~0xFFFu, PAGE_SIZE, 0);
    if (!pd) {
        printf("[execv] Cannot map caller page directory 0x%x\n", user_pd_phys);
        return -1;
    }

    uint32_t copied = 0;
    while (copied < dst_size) {
        uint32_t addr = src_addr + copied;
        if (addr < src_addr || addr >= 0xC0000000u) break;

        uint32_t pde = pd[(addr >> 22) & 0x3FFu];
        if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) {
            printf("[execv] Invalid user path PDE at 0x%x: 0x%x\n", addr, pde);
            break;
        }
        uint32_t *pt = (uint32_t *)map_highmem_physical(
            pde & ~0xFFFu, PAGE_SIZE, 0);
        if (!pt) {
            printf("[execv] Cannot map path page table for 0x%x\n", addr);
            break;
        }

        uint32_t pte = pt[(addr >> 12) & 0x3FFu];
        if (!(pte & PAGE_PRESENT) || !(pte & PAGE_USER)) {
            printf("[execv] Invalid user path PTE at 0x%x: 0x%x\n", addr, pte);
            break;
        }
        const char *page = (const char *)map_highmem_physical(
            pte & ~0xFFFu, PAGE_SIZE, 0);
        if (!page) {
            printf("[execv] Cannot map user path page for 0x%x\n", addr);
            break;
        }

        uint32_t offset = addr & 0xFFFu;
        uint32_t chunk = PAGE_SIZE - offset;
        if (chunk > dst_size - copied) chunk = dst_size - copied;
        for (uint32_t j = 0; j < chunk; ++j) {
            dst[copied++] = page[offset + j];
            if (dst[copied - 1] == '\0') return 0;
        }
    }

    dst[dst_size - 1] = '\0';
    printf("[execv] User path at 0x%x is unmapped or not NUL-terminated\n", src_addr);
    return -1;
}

static int copy_exec_user_word(uint32_t *out, uint32_t src_addr,
                               uint32_t user_pd_phys)
{
    if (!out || src_addr >= 0xC0000000u || user_pd_phys == 0) return -1;
    uint32_t *pd = (uint32_t *)map_highmem_physical(
        user_pd_phys & ~0xFFFu, PAGE_SIZE, 0);
    if (!pd) return -1;
    uint32_t copied = 0;
    while (copied < sizeof(*out)) {
        uint32_t addr = src_addr + copied;
        if (addr < src_addr || addr >= 0xC0000000u) return -1;
        uint32_t pde = pd[(addr >> 22) & 0x3FFu];
        if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) return -1;
        uint32_t *pt = (uint32_t *)map_highmem_physical(
            pde & ~0xFFFu, PAGE_SIZE, 0);
        if (!pt) return -1;
        uint32_t pte = pt[(addr >> 12) & 0x3FFu];
        if (!(pte & PAGE_PRESENT) || !(pte & PAGE_USER)) return -1;
        const uint8_t *page = (const uint8_t *)map_highmem_physical(
            pte & ~0xFFFu, PAGE_SIZE, 0);
        if (!page) return -1;
        uint32_t chunk = PAGE_SIZE - (addr & 0xFFFu);
        if (chunk > sizeof(*out) - copied) chunk = sizeof(*out) - copied;
        memcpy((uint8_t *)out + copied, page + (addr & 0xFFFu), chunk);
        copied += chunk;
    }
    return 0;
}

int do_execv(const char *path, char *const user_argv[], struct trapframe *tf)
{
        if (!tf) return -1;
        uint32_t saved_cr3;
        __asm__ volatile("movl %%cr3, %0" : "=r"(saved_cr3));
        // execv(path, argv) ????????????ELF ?????????
        printf("[execv] path=0x%x\n", (uint32_t)path);

        // ---- 1. Copy path from the caller's private address space ----
        char kpath[256];
        task_t *caller = current_task[logical_cpu_id()];
        uint32_t caller_pd = caller && caller->cr3
                           ? (uint32_t)caller->cr3
                           : kernel_page_directory_phys;
        if (copy_exec_path(kpath, sizeof(kpath), path, caller_pd) < 0)
            return -1;
        printf("[execv] path='%s'\n", kpath);

        /* Keep a small, explicit argv bound for this kernel's fixed user
         * stack. A supplied argv follows the usual execv convention. */
        char arg_data[8][128];
        int argc = 0;
        uint32_t argv_addr = (uint32_t)user_argv;
        if (argv_addr && argv_addr < 0xC0000000u) {
            for (int i = 0; i < 8; ++i) {
                uint32_t arg_addr = 0;
                if (copy_exec_user_word(&arg_addr, argv_addr + i * 4u,
                                        caller_pd) < 0) {
                    printf("[execv] Invalid argv pointer array\n");
                    return -1;
                }
                if (!arg_addr) break;
                if (arg_addr >= 0xC0000000u ||
                    copy_exec_path(arg_data[argc], sizeof(arg_data[argc]),
                                   (const char *)arg_addr, caller_pd) < 0) {
                    printf("[execv] Invalid or oversized argv[%d]\n", i);
                    return -1;
                }
                argc++;
                if (i == 7) {
                    uint32_t extra = 0;
                    if (copy_exec_user_word(&extra, argv_addr + 8u * 4u,
                                            caller_pd) < 0 || extra != 0) {
                        printf("[execv] Too many arguments (maximum 8)\n");
                        return -1;
                    }
                }
            }
        }
        if (argc == 0) {
            strncpy(arg_data[0], kpath, sizeof(arg_data[0]) - 1);
            arg_data[0][sizeof(arg_data[0]) - 1] = 0;
            argc = 1;
        }

        // ---- 2. ?????????????????????ELF ?????? ----
        struct file *fp = filp_open(kpath, 0);
        if (!fp) { printf("[execv] Cannot open '%s'\n", kpath); return -1; }
        printf("[execv] File opened, inode=%d\n", fp->f_inode->i_ino);

        uint32_t file_size = (uint32_t)filp_lseek(fp, 0, 2);
        filp_lseek(fp, 0, 0);
        if (file_size < sizeof(Elf32_Ehdr) || file_size > 16*1024*1024) {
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

        if ((uint32_t)total_read != file_size) {
            printf("[execv] Incomplete file read: got=%u expected=%u\n",
                   (uint32_t)total_read, file_size);
            kfree(elf_buf);
            return -1;
        }

        // ---- 3. ?????? ELF ----
        Elf32_Ehdr *eh = (Elf32_Ehdr *)elf_buf;
        if (eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' ||
            eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F') {
            printf("[execv] Not a valid ELF\n");
            kfree(elf_buf); return -1;
        }
        if (eh->e_ident[4] != 1 || eh->e_ident[5] != 1 ||
            eh->e_ehsize < sizeof(Elf32_Ehdr) ||
            eh->e_phentsize != sizeof(Elf32_Phdr) || eh->e_phnum == 0 ||
            eh->e_phoff > file_size ||
            (uint32_t)eh->e_phnum >
                (file_size - eh->e_phoff) / sizeof(Elf32_Phdr)) {
            printf("[execv] Invalid ELF header/program-header table\n");
            kfree(elf_buf);
            return -1;
        }
        printf("[execv] ELF entry=0x%x phoff=%u phnum=%u\n",
               eh->e_entry, eh->e_phoff, eh->e_phnum);

        /* Page-table construction uses the kernel highmem window.  Keep the
         * kernel address space active for the complete image construction;
         * switching back between individual map_page calls can leave a newly
         * allocated highmem-window PDE unavailable to the next access. */
        if (saved_cr3 != kernel_page_directory_phys)
            __asm__ volatile("movl %0, %%cr3" :: "r"(kernel_page_directory_phys)
                             : "memory");

        // ---- 5. ?????? PT_LOAD ???----
        {
            Elf32_Phdr *ph = (Elf32_Phdr *)(elf_buf + eh->e_phoff);
            for (int i = 0; i < eh->e_phnum; i++, ph++) {
                if (ph->p_type != 1) continue;
                uint32_t va = ph->p_vaddr, memsz = ph->p_memsz;
                uint32_t filesz = ph->p_filesz, file_off = ph->p_offset;
                if (filesz > memsz || file_off > file_size ||
                    filesz > file_size - file_off ||
                    (memsz && (va < 0x00400000u || va >= 0xB0000000u ||
                               memsz > 0xB0000000u - va))) {
                    printf("[execv] Invalid PT_LOAD range: va=0x%x memsz=0x%x off=0x%x filesz=0x%x\n",
                           va, memsz, file_off, filesz);
                    kfree(elf_buf);
                    goto execv_done;
                }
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
            uint32_t top_stack_phys = 0;
            for (int i = 0; i < 129; i++) {
                uint32_t sp = pmm_alloc_page();
                if (!sp) { kfree(elf_buf); goto execv_done; }
                uint32_t sva = 0xC0000000 - (i + 1) * 4096;
                if (i == 0) top_stack_phys = sp;
                map_page(map_target_pd, sva, sp, 0x007);
            }
            uint8_t *stack_page = (uint8_t *)map_highmem_physical(
                top_stack_phys, PAGE_SIZE, 0x3);
            if (!stack_page) { kfree(elf_buf); goto execv_done; }
            uint32_t cursor = PAGE_SIZE;
            uint32_t user_argv_va[8];
            for (int i = argc - 1; i >= 0; --i) {
                uint32_t len = 0;
                while (len < sizeof(arg_data[i]) && arg_data[i][len]) len++;
                if (cursor < len + 1) { kfree(elf_buf); goto execv_done; }
                cursor -= len + 1;
                memcpy(stack_page + cursor, arg_data[i], len + 1);
                user_argv_va[i] = 0xBFFFF000u + cursor;
            }
            cursor &= ~3u;
            uint32_t vector_bytes = (uint32_t)(argc + 1) * sizeof(uint32_t);
            if (cursor < vector_bytes + 12u) { kfree(elf_buf); goto execv_done; }
            cursor -= vector_bytes;
            uint32_t argv_va = 0xBFFFF000u + cursor;
            uint32_t *argv_words = (uint32_t *)(stack_page + cursor);
            for (int i = 0; i < argc; ++i) argv_words[i] = user_argv_va[i];
            argv_words[argc] = 0;
            uint32_t frame_va = argv_va - 12u;
            uint32_t *frame = (uint32_t *)(stack_page + cursor - 12u);
            frame[0] = 0;
            frame[1] = (uint32_t)argc;
            frame[2] = argv_va;
            if (tf) tf->esp = frame_va;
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
            tf->ebp     = 0;
            tf->eax     = 0;

            task_t *ct = current_task[logical_cpu_id()];
            if (ct) ct->user_stack = (uint32_t*)0xC0000000;

            printf("[execv] Done: eip=0x%x esp=0x%x entry=0x%x\n",
                   tf->eip, tf->esp, eh->e_entry);
        }

        kfree(elf_buf);
        if (saved_cr3 != kernel_page_directory_phys)
            __asm__ volatile("movl %0, %%cr3" :: "r"(saved_cr3) : "memory");
        return 0;

        execv_done:
        if (saved_cr3 != kernel_page_directory_phys)
            __asm__ volatile("movl %0, %%cr3" :: "r"(saved_cr3) : "memory");
        return -1;
}
