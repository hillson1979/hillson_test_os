# Hillson OS native AI Agent (i386 user ELF)
# Run from this directory: make
CC ?= gcc
TARGET_ARCH := -m32
CFLAGS := $(TARGET_ARCH) -O2 -Wall -Wextra -ffreestanding -nostdlib -nostdinc \
          -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
          -mno-sse -mno-sse2 -mno-mmx -mfpmath=387 \
          -I. -I../../user -I../../include
LDFLAGS := $(TARGET_ARCH) -nostdlib -static -no-pie -T ../../user/ts.ld
LIBGCC := $(shell $(CC) $(TARGET_ARCH) -print-libgcc-file-name)
SOURCES := agent.c util.c memory.c diagnostics.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := agent.elf
USERLIB := libuser_agent.o ../../lvgl/string_compat.o ../../lvgl/libgcc_compat.o

.PHONY: all clean
all: $(TARGET)

$(TARGET): $(OBJECTS) $(USERLIB) ../../user/ts.ld
	$(CC) $(LDFLAGS) -Wl,-Map=agent.map -o $@ $(OBJECTS) $(USERLIB) $(LIBGCC)
	@mkdir -p ../../iso/boot
	cp $@ ../../iso/boot/

libuser_agent.o: ../../user/libuser.c ../../user/libuser.h
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.c agent.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) libuser_agent.o $(TARGET) agent.map
