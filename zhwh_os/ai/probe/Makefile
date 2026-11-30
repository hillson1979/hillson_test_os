CC = gcc
CFLAGS = -m32 -O2 -Wall -Wextra -Werror -ffreestanding -nostdlib -nostdinc \
         -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
         -mno-sse -mno-sse2 -mno-mmx -mfpmath=387 \
         -I../../user -I../../include
LDFLAGS = -m32 -nostdlib -static -no-pie -T ../../user/ts.ld
TARGET = gguf_probe.elf
BUILD_DIR = build
OSLIB = $(BUILD_DIR)/libuser_probe.o

.PHONY: all clean
all: $(TARGET)

$(TARGET): $(BUILD_DIR)/gguf_probe.o $(OSLIB) ../../user/ts.ld
	$(CC) $(LDFLAGS) -Wl,-Map=gguf_probe.map -o $@ $(BUILD_DIR)/gguf_probe.o $(OSLIB)

$(BUILD_DIR)/gguf_probe.o: src/gguf_probe.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/libuser_probe.o: ../../user/libuser.c ../../user/libuser.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

clean:
	rm -f $(BUILD_DIR)/*.o
	rmdir $(BUILD_DIR) 2>/dev/null || true
	rm -f $(TARGET) gguf_probe.map
