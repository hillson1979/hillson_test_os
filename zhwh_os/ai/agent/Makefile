# Hillson OS native AI Agent (i386 user ELF)
# From this directory: make
# Or from zhwh_os/: make ai-agent
CC = gcc
TARGET_ARCH = -m32
CFLAGS = $(TARGET_ARCH) -O2 -Wall -Wextra -ffreestanding -nostdlib -nostdinc \
         -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
         -mno-tls-direct-seg-refs -mno-sse -mno-sse2 -mno-sse3 \
         -mno-ssse3 -mno-mmx -mno-3dnow -mno-avx -mfpmath=387 \
         -I. -I../../user -I../../include
LDFLAGS = $(TARGET_ARCH) -nostdlib -static -no-pie -T ../../user/ts.ld
LIBGCC := $(shell $(CC) $(TARGET_ARCH) -print-libgcc-file-name)
SOURCES = agent.c util.c memory.c diagnostics.c orchestrator.c
OBJECTS = $(SOURCES:.c=.o)
TARGET = agent.elf
COMPAT_OBJS = ../../lvgl/string_compat.o ../../lvgl/libgcc_compat.o
USERLIB = libuser_agent.o $(COMPAT_OBJS)

.PHONY: all clean
all: $(TARGET)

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

%.o: %.c agent.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) libuser_agent.o $(TARGET) agent.map $(COMPAT_OBJS)
