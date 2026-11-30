#ifndef HILLSON_AI_TOOLCHAIN_H
#define HILLSON_AI_TOOLCHAIN_H

/* USB-hosted i686 toolchain inventory for the Hillson OS Agent. */

#define AI_TOOLCHAIN_ROOT "/usb/toolchains/i686-elf"
#define AI_TOOLCHAIN_BIN AI_TOOLCHAIN_ROOT "/bin"
#define AI_TOOLCHAIN_MANIFEST AI_TOOLCHAIN_ROOT "/TOOLCHAIN.MF"

#define AI_TOOLCHAIN_OK 0
#define AI_TOOLCHAIN_ERR_USB -1
#define AI_TOOLCHAIN_ERR_FILES -2
#define AI_TOOLCHAIN_ERR_ABI -3
#define AI_TOOLCHAIN_ERR_RUNTIME -4

/*
 * Probe the mounted USB volume, list the toolchain directory, inspect the
 * compiler/linker ELF headers, and read the optional TOOLCHAIN.MF manifest.
 */
int ai_toolchain_check(void);

/*
 * Deliberately refuses to launch GCC until the OS provides a compatible
 * native process/runtime ABI. This is a safety gate, not a fake build.
 */
int ai_toolchain_build(const char *source_path);

#endif
