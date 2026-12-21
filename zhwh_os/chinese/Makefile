CC = gcc
TARGET_ARCH = -m32
CFLAGS = $(TARGET_ARCH) -g -O0 -Wall -ffreestanding -nostdlib -nostdinc \
	-fno-builtin -fno-stack-protector -fno-pic -mno-tls-direct-seg-refs
INCLUDES = -Iinclude -I../include -I../include/lvgl -I../lvgl/source -I../lvgl/source/src

OBJS = utf8.o font_lvgl_simsun.o font_simsun_data.o pinyin.o pinyin_dict.o

all: $(OBJS)

%.o: %.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

clean:
	rm -f $(OBJS)

.PHONY: all clean
