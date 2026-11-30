/*
 * Read-only post-boot probe for a GGUF model on the mounted USB FAT32 volume.
 * This deliberately does not load tensor payloads or invoke inference.
 */
#include <stdint.h>
#include "libuser.h"

#define GGUF_PATH "/usb/granite.gguf"
#define READ_CHUNK (64 * 1024)

static void ai_log_event(const char *message)
{
    int length = 0;
    while (message[length] && length < 511)
        length++;
    if (length > 0)
        __asm__ volatile("int $0x80" : : "a"(91), "b"(message), "c"(length)
                         : "memory");
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_u64(const uint8_t *p)
{
    return (uint64_t)read_u32(p) | ((uint64_t)read_u32(p + 4) << 32);
}

static int read_exact(int fd, uint8_t *buffer, int length)
{
    int done = 0;
    while (done < length) {
        int got = read(fd, (char *)buffer + done, length - done);
        if (got <= 0)
            return -1;
        done += got;
    }
    return 0;
}

static int skip_bytes(int fd, uint64_t length)
{
    uint8_t buffer[256];
    while (length > 0) {
        int chunk = length > sizeof(buffer) ? (int)sizeof(buffer) : (int)length;
        if (read_exact(fd, buffer, chunk) < 0)
            return -1;
        length -= (uint64_t)chunk;
    }
    return 0;
}

static int read_string(int fd, char *buffer, int capacity, uint64_t *full_length)
{
    uint8_t raw_length[8];
    if (read_exact(fd, raw_length, sizeof(raw_length)) < 0)
        return -1;

    uint64_t length = read_u64(raw_length);
    if (full_length)
        *full_length = length;

    int copy_length = length < (uint64_t)(capacity - 1)
                    ? (int)length : capacity - 1;
    if (copy_length > 0 && read_exact(fd, (uint8_t *)buffer, copy_length) < 0)
        return -1;
    buffer[copy_length] = '\0';

    if (length > (uint64_t)copy_length &&
        skip_bytes(fd, length - (uint64_t)copy_length) < 0)
        return -1;
    return 0;
}

static int metadata_value_size(uint32_t type, uint64_t *size)
{
    switch (type) {
    case 0: case 1: case 7: *size = 1; return 0;
    case 2: case 3: *size = 2; return 0;
    case 4: case 5: case 6: *size = 4; return 0;
    case 10: case 11: case 12: *size = 8; return 0;
    default: return -1;
    }
}

static int skip_metadata_value(int fd, uint32_t type)
{
    uint8_t raw[8];
    uint64_t size;

    if (type == 8) /* STRING */
        return read_string(fd, (char *)raw, sizeof(raw), 0);

    if (type == 9) { /* ARRAY */
        uint8_t array_header[12];
        if (read_exact(fd, array_header, sizeof(array_header)) < 0)
            return -1;
        uint32_t element_type = read_u32(array_header);
        uint64_t count = read_u64(array_header + 4);
        if (count > 1000000)
            return -1;

        if (element_type == 8) {
            for (uint64_t i = 0; i < count; i++) {
                if (read_string(fd, (char *)raw, sizeof(raw), 0) < 0)
                    return -1;
            }
            return 0;
        }

        if (metadata_value_size(element_type, &size) < 0 ||
            count > 0x7fffffffffffffffULL / size)
            return -1;
        return skip_bytes(fd, count * size);
    }

    if (metadata_value_size(type, &size) < 0)
        return -1;
    return read_exact(fd, raw, (int)size);
}

static int check_metadata(int fd, uint64_t count)
{
    char key[128];
    char value[192];
    uint32_t vocab = 0, layers = 0, embedding = 0;
    uint32_t heads = 0, kv_heads = 0, eos = 0;
    int saw_arch = 0, saw_name = 0;

    if (count > 100000)
        return -1;

    for (uint64_t i = 0; i < count; i++) {
        uint8_t raw_type[4];
        uint32_t type;
        uint64_t value_length;

        if (read_string(fd, key, sizeof(key), 0) < 0 ||
            read_exact(fd, raw_type, sizeof(raw_type)) < 0)
            return -1;
        type = read_u32(raw_type);

        if (type == 8) {
            if (read_string(fd, value, sizeof(value), &value_length) < 0)
                return -1;
            if (value_length >= sizeof(value))
                printf("[GGUF probe] metadata string truncated for %s\n", key);
            if (key[0] == 'g' && key[1] == 'e' && key[2] == 'n' &&
                key[3] == 'e' && key[4] == 'r' && key[5] == 'a' &&
                key[6] == 'l' && key[7] == '.' && key[8] == 'a' &&
                key[9] == 'r' && key[10] == 'c' && key[11] == 'h' &&
                key[12] == 'i' && key[13] == 't' && key[14] == 'e' &&
                key[15] == 'c' && key[16] == 't' && key[17] == 'u' &&
                key[18] == 'r' && key[19] == 'e' && key[20] == '\0') {
                printf("[GGUF probe] architecture: %s\n", value);
                saw_arch = 1;
            } else if (key[0] == 'g' && key[1] == 'e' && key[2] == 'n' &&
                       key[3] == 'e' && key[4] == 'r' && key[5] == 'a' &&
                       key[6] == 'l' && key[7] == '.' && key[8] == 'n' &&
                       key[9] == 'a' && key[10] == 'm' && key[11] == 'e' &&
                       key[12] == '\0') {
                printf("[GGUF probe] model name: %s\n", value);
                saw_name = 1;
            }
            continue;
        }

        if (type == 9) {
            if (key[0] == 't' && key[1] == 'o' && key[2] == 'k' &&
                key[3] == 'e' && key[4] == 'n' && key[5] == 'i' &&
                key[6] == 'z' && key[7] == 'e' && key[8] == 'r' &&
                key[9] == '.' && key[10] == 'g' && key[11] == 'g' &&
                key[12] == 'm' && key[13] == 'l' && key[14] == '.' &&
                key[15] == 't' && key[16] == 'o' && key[17] == 'k' &&
                key[18] == 'e' && key[19] == 'n' && key[20] == 's' &&
                key[21] == '\0') {
                uint8_t array_header[12];
                if (read_exact(fd, array_header, sizeof(array_header)) < 0 ||
                    read_u32(array_header) != 8)
                    return -1;
                uint64_t token_count = read_u64(array_header + 4);
                printf("[GGUF probe] tokenizer token count: %u\n",
                       (uint32_t)token_count);
                if (token_count > 1000000)
                    return -1;
                for (uint64_t token = 0; token < token_count; token++) {
                    if (read_string(fd, value, sizeof(value), 0) < 0)
                        return -1;
                }
                continue;
            }
            if (skip_metadata_value(fd, type) < 0)
                return -1;
            continue;
        }

        if (metadata_value_size(type, &value_length) < 0)
            return -1;
        if (value_length > sizeof(raw_type) ||
            read_exact(fd, raw_type, (int)value_length) < 0)
            return -1;
        uint64_t number = value_length == 8 ? read_u64(raw_type) :
                          value_length == 4 ? read_u32(raw_type) : raw_type[0];

        if (type == 4) {
            if (key[0] == 'g' && key[1] == 'r' && key[2] == 'a' &&
                key[3] == 'n' && key[4] == 'i' && key[5] == 't' &&
                key[6] == 'e' && key[7] == '.' && key[8] == 'v' &&
                key[9] == 'o' && key[10] == 'c' && key[11] == 'a' &&
                key[12] == 'b' && key[13] == '_' && key[14] == 's' &&
                key[15] == 'i' && key[16] == 'z' && key[17] == 'e' &&
                key[18] == '\0')
                vocab = (uint32_t)number;
            else if (key[0] == 'g' && key[1] == 'r' && key[2] == 'a' &&
                     key[3] == 'n' && key[4] == 'i' && key[5] == 't' &&
                     key[6] == 'e' && key[7] == '.' && key[8] == 'b' &&
                     key[9] == 'l' && key[10] == 'o' && key[11] == 'c' &&
                     key[12] == 'k' && key[13] == '_' && key[14] == 'c' &&
                     key[15] == 'o' && key[16] == 'u' && key[17] == 'n' &&
                     key[18] == 't' && key[19] == '\0')
                layers = (uint32_t)number;
            else if (key[0] == 'g' && key[1] == 'r' && key[2] == 'a' &&
                     key[3] == 'n' && key[4] == 'i' && key[5] == 't' &&
                     key[6] == 'e' && key[7] == '.' && key[8] == 'e' &&
                     key[9] == 'm' && key[10] == 'b' && key[11] == 'e' &&
                     key[12] == 'd' && key[13] == 'd' && key[14] == 'i' &&
                     key[15] == 'n' && key[16] == 'g' && key[17] == '_' &&
                     key[18] == 'l' && key[19] == 'e' && key[20] == 'n' &&
                     key[21] == 'g' && key[22] == 't' && key[23] == 'h' &&
                     key[24] == '\0')
                embedding = (uint32_t)number;
            else if (key[0] == 'g' && key[1] == 'r' && key[2] == 'a' &&
                     key[3] == 'n' && key[4] == 'i' && key[5] == 't' &&
                     key[6] == 'e' && key[7] == '.' && key[8] == 'a' &&
                     key[9] == 't' && key[10] == 't' && key[11] == 'e' &&
                     key[12] == 'n' && key[13] == 't' && key[14] == 'i' &&
                     key[15] == 'o' && key[16] == 'n' && key[17] == '.' &&
                     key[18] == 'h' && key[19] == 'e' && key[20] == 'a' &&
                     key[21] == 'd' && key[22] == '_' && key[23] == 'c' &&
                     key[24] == 'o' && key[25] == 'u' && key[26] == 'n' &&
                     key[27] == 't' && key[28] == '\0')
                heads = (uint32_t)number;
            else if (key[0] == 'g' && key[1] == 'r' && key[2] == 'a' &&
                     key[3] == 'n' && key[4] == 'i' && key[5] == 't' &&
                     key[6] == 'e' && key[7] == '.' && key[8] == 'a' &&
                     key[9] == 't' && key[10] == 't' && key[11] == 'e' &&
                     key[12] == 'n' && key[13] == 't' && key[14] == 'i' &&
                     key[15] == 'o' && key[16] == 'n' && key[17] == '.' &&
                     key[18] == 'h' && key[19] == 'e' && key[20] == 'a' &&
                     key[21] == 'd' && key[22] == '_' && key[23] == 'c' &&
                     key[24] == 'o' && key[25] == 'u' && key[26] == 'n' &&
                     key[27] == 't' && key[28] == '_' && key[29] == 'k' &&
                     key[30] == 'v' && key[31] == '\0')
                kv_heads = (uint32_t)number;
            else if (key[0] == 't' && key[1] == 'o' && key[2] == 'k' &&
                     key[3] == 'e' && key[4] == 'n' && key[5] == 'i' &&
                     key[6] == 'z' && key[7] == 'e' && key[8] == 'r' &&
                     key[9] == '.' && key[10] == 'g' && key[11] == 'g' &&
                     key[12] == 'm' && key[13] == 'l' && key[14] == '.' &&
                     key[15] == 'e' && key[16] == 'o' && key[17] == 's' &&
                     key[18] == '_' && key[19] == 't' && key[20] == 'o' &&
                     key[21] == 'k' && key[22] == 'e' && key[23] == 'n' &&
                     key[24] == '_' && key[25] == 'i' && key[26] == 'd' &&
                     key[27] == '\0')
                eos = (uint32_t)number;
        }
    }

    printf("[GGUF probe] vocab=%u layers=%u embd=%u heads=%u kv_heads=%u eos=%u\n",
           vocab, layers, embedding, heads, kv_heads, eos);
    return saw_arch && saw_name && vocab && layers && embedding && heads && kv_heads
         ? 0 : -1;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    ai_log_event("[AI] GGUF probe started; model remains on USB\n");
    printf("[GGUF probe] post-boot USB model I/O check (read-only)\n");
    printf("[GGUF probe] opening %s\n", GGUF_PATH);
    ai_log_event("[AI] opening /usb/granite.gguf\n");

    int fd = open(GGUF_PATH, O_RDONLY);
    if (fd < 0) {
        printf("[GGUF probe] OPEN FAILED; verify USB is mounted at /usb\n");
        return 1;
    }

    int file_size = lseek(fd, 0, 2);
    if (file_size <= 24 || lseek(fd, 0, 0) != 0) {
        printf("[GGUF probe] SIZE/SEEK FAILED (size=%d)\n", file_size);
        close(fd);
        return 1;
    }
    printf("[GGUF probe] file size: %d bytes\n", file_size);
    ai_log_event("[AI] model opened; file size and seek are available\n");

    uint8_t header[24];
    if (read_exact(fd, header, sizeof(header)) < 0 ||
        header[0] != 'G' || header[1] != 'G' ||
        header[2] != 'U' || header[3] != 'F') {
        printf("[GGUF probe] invalid or unreadable GGUF header\n");
        close(fd);
        return 1;
    }

    uint32_t version = read_u32(header + 4);
    uint64_t tensor_count = read_u64(header + 8);
    uint64_t metadata_count = read_u64(header + 16);
    printf("[GGUF probe] version=%u tensors=%u metadata=%u\n",
           version, (uint32_t)tensor_count, (uint32_t)metadata_count);
    if (version != 3 || tensor_count == 0 || metadata_count == 0 ||
        check_metadata(fd, metadata_count) < 0) {
        ai_log_event("[AI] GGUF header or metadata validation failed\n");
        printf("[GGUF probe] metadata parse/validation FAILED\n");
        close(fd);
        return 1;
    }

    int payload_position = lseek(fd, 0, 1);
    if (payload_position < 0) {
        printf("[GGUF probe] current-position seek failed\n");
        close(fd);
        return 1;
    }

    /* Test large offsets without allocating or reading the full model. */
    int tail_offset = file_size - 16;
    if (lseek(fd, tail_offset, 0) != tail_offset) {
        ai_log_event("[AI] near-EOF model seek failed\n");
        printf("[GGUF probe] near-EOF seek failed at %d\n", tail_offset);
        close(fd);
        return 1;
    }
    uint8_t tail[16];
    if (read_exact(fd, tail, sizeof(tail)) < 0) {
        ai_log_event("[AI] near-EOF model read failed\n");
        printf("[GGUF probe] near-EOF read failed\n");
        close(fd);
        return 1;
    }

    /* Sequentially read the entire file in bounded chunks to exercise FAT32. */
    if (lseek(fd, 0, 0) != 0) {
        printf("[GGUF probe] rewind failed\n");
        close(fd);
        return 1;
    }
    uint8_t buffer[READ_CHUNK];
    uint64_t total = 0;
    for (;;) {
        int got = read(fd, (char *)buffer, sizeof(buffer));
        if (got < 0) {
            ai_log_event("[AI] sequential model read failed\n");
            printf("[GGUF probe] sequential read failed at %u bytes\n",
                   (uint32_t)total);
            close(fd);
            return 1;
        }
        if (got == 0)
            break;
        total += (uint32_t)got;
        if ((total & ((64ULL * 1024 * 1024) - 1)) < (uint32_t)got)
            printf("[GGUF probe] read %u / %u MiB\n",
                   (uint32_t)(total / (1024 * 1024)),
                   (uint32_t)(file_size / (1024 * 1024)));
    }

    close(fd);
    if (total != (uint32_t)file_size) {
        ai_log_event("[AI] model size mismatch after sequential read\n");
        printf("[GGUF probe] size mismatch: read %u, expected %u\n",
               (uint32_t)total, (uint32_t)file_size);
        return 1;
    }

    printf("[GGUF probe] PASS: metadata, large-offset seek, and full sequential read\n");
    printf("[GGUF probe] No tensor was loaded and no inference was run\n");
    ai_log_event("[AI] PASS: GGUF metadata and USB file reads completed\n");
    return 0;
}
