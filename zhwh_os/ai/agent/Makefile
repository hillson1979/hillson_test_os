# Hillson OS AI Agent: native i386 user-space ELF.
# Toolchain binaries may live on a mounted development USB volume.
#
# Examples:
#   make
#   make TOOLCHAIN_ROOT=/mnt/usb/toolchains/i686-elf
#   make CROSS_COMPILE=i686-elf-
#   make CC=/mnt/usb/toolchains/bin/i686-elf-gcc LD=/mnt/usb/toolchains/bin/i686-elf-ld
#
# TOOLCHAIN_ROOT is a directory containing bin/<prefix>gcc and bin/<prefix>ld.
# A Linux-hosted cross toolchain is invoked by the host build environment;
# it is not automatically executable inside the current Hillson OS kernel.

TOOLCHAIN_ROOT ?=
CROSS_COMPILE ?=

ifeq ($(strip $(CROSS_COMPILE)),)
ifneq ($(strip $(TOOLCHAIN_ROOT)),)
CROSS_COMPILE := i686-elf-
endif
endif

TOOLCHAIN_BIN := $(if $(TOOLCHAIN_ROOT),$(TOOLCHAIN_ROOT)/bin/,)
TOOLCHAIN_LINKER_PREFIX := $(if $(TOOLCHAIN_ROOT),-B$(TOOLCHAIN_BIN),)
CC = $(TOOLCHAIN_BIN)$(CROSS_COMPILE)gcc
LD = $(TOOLCHAIN_BIN)$(CROSS_COMPILE)ld
HOST_ARCH ?= -m32

CFLAGS ?=
CFLAGS += $(HOST_ARCH) -O2 -Wall -Wextra -Werror
CFLAGS += -ffreestanding -nostdlib -nostdinc
CFLAGS += -fno-builtin -fno-stack-protector -fno-pic -fno-pie
CFLAGS += -mno-sse -mno-sse2 -mno-mmx -mfpmath=387
CFLAGS += -I. -I../../user -I../../include

LDFLAGS += $(HOST_ARCH) -nostdlib -static -no-pie $(TOOLCHAIN_LINKER_PREFIX)
LDFLAGS += -T ../../user/ts.ld

LIBGCC := $(shell $(CC) $(HOST_ARCH) -print-libgcc-file-name)
SOURCES := agent.c util.c memory.c diagnostics.c orchestrator.c toolchain.c selftest.c benchmark.c interrupt_test.c ebpf.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := agent.elf
COMPAT_OBJS := ../../lvgl/string_compat.o ../../lvgl/libgcc_compat.o
USERLIB := libuser_agent.o $(COMPAT_OBJS)

.PHONY: all clean toolchain-info
all: $(TARGET)

toolchain-info:
	@echo "CC: $(CC)"
	@echo "LD: $(LD)"
	@$(CC) --version | head -n 1
	@$(LD) --version | head -n 1

$(TARGET): $(OBJECTS) $(USERLIB) ../../user/ts.ld
	$(CC) $(LDFLAGS) -Wl,-Map=agent.map -o $@ $(OBJECTS) $(USERLIB) $(LIBGCC)
	@mkdir -p ../../iso/boot
	cp $@ ../../iso/boot/

libuser_agent.o: ../../user/libuser.c ../../user/libuser.h
	$(CC) $(CFLAGS) -c $< -o $@

../../lvgl/string_compat.o: ../../lvgl/string_compat.c
	$(CC) $(CFLAGS) -I../../include -c $< -o $@

../../lvgl/libgcc_compat.o: ../../lvgl/libgcc_compat.c
	$(CC) $(CFLAGS) -I../../include -c $< -o $@

%.o: %.c agent.h orchestrator.h toolchain.h selftest.h benchmark.h interrupt_test.h ebpf.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) libuser_agent.o $(TARGET) agent.map $(COMPAT_OBJS)
