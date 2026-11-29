#include "toolchain.h"
#include "agent.h"
#include "../../user/libuser.h"

#define AI_TOOLCHAIN_LIST_MAX 1024
#define AI_TOOLCHAIN_MANIFEST_MAX 512
#define AI_ELF_HEADER_MIN 20

struct elf_probe {
    int present;
    int is_elf;
    int is_32bit;
    int is_little_endian;
    uint16_t machine;
};

static int text_contains(const char *text, const char *needle)
{
    int i;
    int j;

    if (text == 0 || needle == 0 || needle[0] == '\0') {
        return 0;
    }

    for (i = 0; text[i] != '\0'; ++i) {
        for (j = 0; needle[j] != '\0'; ++j) {
            if (text[i + j] == '\0' || text[i + j] != needle[j]) {
                break;
            }
        }

        if (needle[j] == '\0') {
            return 1;
        }
    }

    return 0;
}

static int read_file_prefix(
    const char *path,
    char *buffer,
    int capacity
)
{
    int fd;
    int total = 0;

    if (path == 0 || buffer == 0 || capacity < 1) {
        return -1;
    }

    fd = open(path, O_RDONLY);
    if (fd <= 0) {
        return -1;
    }

    while (total < capacity) {
        int result = read(fd, buffer + total, capacity - total);

        if (result <= 0) {
            break;
        }

        total += result;
    }

    close(fd);
    return total;
}

static struct elf_probe inspect_elf(const char *path)
{
    struct elf_probe probe;
    unsigned char header[AI_ELF_HEADER_MIN];
    int length;

    probe.present = 0;
    probe.is_elf = 0;
    probe.is_32bit = 0;
    probe.is_little_endian = 0;
    probe.machine = 0;

    length = read_file_prefix(path, (char *)header, sizeof(header));
    if (length < 0) {
        return probe;
    }

    probe.present = 1;
    if (length < AI_ELF_HEADER_MIN) {
        return probe;
    }

    probe.is_elf = header[0] == 0x7F
        && header[1] == 'E'
        && header[2] == 'L'
        && header[3] == 'F';

    if (!probe.is_elf) {
        return probe;
    }

    probe.is_32bit = header[4] == 1;
    probe.is_little_endian = header[5] == 1;
    probe.machine = (uint16_t)header[18]
        | ((uint16_t)header[19] << 8);

    return probe;
}

static void print_elf_probe(const char *name, struct elf_probe probe)
{
    printf("[Toolchain] %s: ", name);

    if (!probe.present) {
        printf("missing\n");
        return;
    }

    if (!probe.is_elf) {
        printf("present, not ELF\n");
        return;
    }

    printf(
        "ELF class=%s endian=%s machine=0x%x\n",
        probe.is_32bit ? "32-bit" : "64-bit",
        probe.is_little_endian ? "little" : "big",
        probe.machine
    );
}

static int read_manifest(char *buffer, int capacity)
{
    int length;

    length = read_file_prefix(
        AI_TOOLCHAIN_MANIFEST,
        buffer,
        capacity - 1
    );

    if (length < 0) {
        buffer[0] = '\0';
        return -1;
    }

    buffer[length] = '\0';
    return length;
}

int ai_toolchain_check(void)
{
    char listing[AI_TOOLCHAIN_LIST_MAX];
    char manifest[AI_TOOLCHAIN_MANIFEST_MAX];
    struct elf_probe gcc_probe;
    struct elf_probe ld_probe;
    int list_length;
    int manifest_length;
    int compatible_abi;

    printf("\n[USB Toolchain] probing %s\n", AI_TOOLCHAIN_ROOT);

    /*
     * SYS_LS_DISK explicitly probes /usb and waits briefly for the
     * mass-storage mount. Keep this synchronous probe user-triggered.
     */
    list_length = lsdisk(
        AI_TOOLCHAIN_BIN,
        listing,
        sizeof(listing)
    );

    if (list_length < 0) {
        printf("[USB Toolchain] USB volume or toolchain directory unavailable\n");
        return AI_TOOLCHAIN_ERR_USB;
    }

    if (list_length >= (int)sizeof(listing)) {
        list_length = sizeof(listing) - 1;
    }
    listing[list_length] = '\0';

    printf("[USB Toolchain] directory listing (%d bytes):\n", list_length);
    printf("%s", listing);

    gcc_probe = inspect_elf(AI_TOOLCHAIN_BIN "/i686-elf-gcc");
    ld_probe = inspect_elf(AI_TOOLCHAIN_BIN "/i686-elf-ld");

    print_elf_probe("i686-elf-gcc", gcc_probe);
    print_elf_probe("i686-elf-ld", ld_probe);

    if (!gcc_probe.present || !ld_probe.present) {
        printf("[USB Toolchain] GCC or LD is missing\n");
        return AI_TOOLCHAIN_ERR_FILES;
    }

    if (!gcc_probe.is_elf || !ld_probe.is_elf) {
        printf("[USB Toolchain] compiler/linker file is not a valid ELF image\n");
        return AI_TOOLCHAIN_ERR_ABI;
    }

    if (!gcc_probe.is_32bit || !ld_probe.is_32bit
        || !gcc_probe.is_little_endian || !ld_probe.is_little_endian
        || gcc_probe.machine != 3 || ld_probe.machine != 3) {
        printf("[USB Toolchain] expected little-endian ELF32 / EM_386 tools\n");
        printf("[USB Toolchain] these files cannot be loaded by the current i386 ELF loader\n");
        return AI_TOOLCHAIN_ERR_ABI;
    }

    manifest_length = read_manifest(manifest, sizeof(manifest));
    if (manifest_length < 0) {
        printf("[USB Toolchain] TOOLCHAIN.MF not found\n");
        printf("[USB Toolchain] ELF32/i386 is not enough to prove OS ABI compatibility\n");
        return AI_TOOLCHAIN_ERR_ABI;
    }

    compatible_abi = text_contains(
        manifest,
        "target=hillson-i386-user-v1"
    );

    printf("[USB Toolchain] manifest: %d bytes\n", manifest_length);
    printf(
        "[USB Toolchain] target ABI: %s\n",
        compatible_abi ? "hillson-i386-user-v1" : "not recognized"
    );

    if (!compatible_abi) {
        printf("[USB Toolchain] refusing to execute an unknown toolchain ABI\n");
        return AI_TOOLCHAIN_ERR_ABI;
    }

    printf("[USB Toolchain] package layout and ABI marker look compatible\n");
    printf("[USB Toolchain] runtime execution is still gated by missing process APIs\n");
    return AI_TOOLCHAIN_ERR_RUNTIME;
}

int ai_toolchain_build(const char *source_path)
{
    if (source_path == 0 || source_path[0] == '\0') {
        printf("[Build] usage: build <source-file>\n");
        return AI_TOOLCHAIN_ERR_FILES;
    }

    printf("\n[Build] requested source: %s\n", source_path);

    if (ai_toolchain_check() != AI_TOOLCHAIN_OK) {
        printf("[Build] blocked: USB toolchain is not executable by this OS yet\n");
        return AI_TOOLCHAIN_ERR_RUNTIME;
    }

    /*
     * No shell, fork/exec replacement, pipes, wait, or complete POSIX process
     * runtime is currently exposed to user programs. Do not call spawn():
     * its kernel implementation is a special-purpose single-task path.
     */
    printf("[Build] blocked: native compiler runtime is not implemented\n");
    printf("[Build] required: general process creation, wait/exit status, pipes,\n");
    printf("        argv/env support, and the Hillson user ABI runtime\n");

    return AI_TOOLCHAIN_ERR_RUNTIME;
}
