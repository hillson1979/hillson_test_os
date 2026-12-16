CC = gcc
LD = gcc
TARGET_ARCH = -m32
CFLAGS = $(TARGET_ARCH) -g -O0 -Wall -ffreestanding -nostdlib -nostdinc \
          -fno-builtin -fno-stack-protector -fno-pic -fno-threadsafe-statics \
          -mno-tls-direct-seg-refs
LDFLAGS = $(TARGET_ARCH) -nostdlib -static -T ../ts.ld
INCLUDES = -I. -I../../user -I../../include
TARGET = longrun.elf
OBJS = longrun.o ../../user/libuser.o

all: $(TARGET)

$(TARGET): $(OBJS) ../ts.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

longrun.o: longrun.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

../../user/libuser.o: ../../user/libuser.c ../../user/libuser.h
	$(CC) $(CFLAGS) -I../../user -c $< -o $@

clean:
	rm -f $(TARGET) longrun.o ../../user/libuser.o

.PHONY: all clean
