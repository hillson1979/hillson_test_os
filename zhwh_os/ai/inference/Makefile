# Standalone user-space Granite inference target.
# The GGUF model remains on the USB volume and is never bundled in the ELF.
CC = gcc
CFLAGS = -m32 -O2 -Wall -ffreestanding -nostdlib -nostdinc \
         -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
         -mno-tls-direct-seg-refs -mno-sse -mno-sse2 -mno-sse3 \
         -mno-ssse3 -mno-mmx -mno-3dnow -mno-avx -mfpmath=387
INC = -I../../include -Iinclude -I.
SRC = infer.c ggml/gguf.c ggml/matmul.c tokenizer.c transformer.c
OBJ = $(addprefix build/,$(SRC:.c=.o))
TARGET = ai.elf
LIBGCC := $(shell $(CC) -m32 -print-libgcc-file-name)
OSLIB = build/libuser_ai.o

.PHONY: all clean
all: $(TARGET)

.PHONY: test-quant clean-test-quant
test-quant:
	$(CC) -O2 -Wall -Wextra -Werror -Iinclude -o build/test_quant \
		test_quant.c ggml/matmul.c -lm
	./build/test_quant
	$(CC) -O2 -Wall -Wextra -Werror -DGGUF_TOKENIZER_HOST_TEST -Iinclude -o build/test_tokenizer \
		test_tokenizer.c tokenizer.c
	./build/test_tokenizer
	$(CC) -O2 -Wall -Wextra -Werror -DGGUF_HOST_TEST -DGGUF_TOKENIZER_HOST_TEST \
		-Iinclude -o build/test_gguf_host test_gguf_host.c ggml/gguf.c tokenizer.c ggml/matmul.c -lm
	./build/test_gguf_host ../models/granite.gguf

clean-test-quant:
	rm -f build/test_quant build/test_tokenizer build/test_gguf_host

$(TARGET): $(OBJ) $(OSLIB) ../../user/ts.ld
	$(CC) -m32 -nostdlib -static -no-pie -T ../../user/ts.ld \
		-Wl,-Map=ai.map -o $@ $(OBJ) $(OSLIB) $(LIBGCC)
	cp $@ ../../iso/boot/

build/libuser_ai.o: ../../user/libuser.c ../../user/libuser.h | build
	$(CC) $(CFLAGS) -DLIBUSER_NO_START -I../../user -I../../include -c $< -o $@

build/%.o: %.c
	mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

build:
	mkdir -p $@

clean:
	rm -f $(OBJ) $(OSLIB)
	rmdir build/ggml build 2>/dev/null || true
	rm -f $(TARGET) ai.map
