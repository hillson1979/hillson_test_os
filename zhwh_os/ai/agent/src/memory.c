#include "agent.h"
#include "../../../user/libuser.h"

static int append_u32(char *dst, uint32_t value)
{
    char digits[11];
    int count = 0;
    int i;

    if (value == 0) {
        dst[0] = '0';
        return 1;
    }

    while (value != 0 && count < (int)sizeof(digits)) {
        digits[count++] = (char)('0' + (value % 10));
        value /= 10;
    }

    for (i = 0; i < count; ++i) {
        dst[i] = digits[count - i - 1];
    }

    return count;
}

int ai_memory_append(const char *message)
{
    char record[AI_LINE_MAX + 32];
    int length = 0;
    int i;
    int fd;
    int written = 0;
    uint32_t now = time_seconds();

    record[length++] = '[';
    length += append_u32(record + length, now);
    record[length++] = ']';
    record[length++] = ' ';

    for (i = 0;
         message != 0 && message[i] != '\0'
             && length < (int)sizeof(record) - 2;
         ++i) {
        record[length++] = message[i];
    }

    record[length++] = '\n';

    fd = open(AI_MEMORY_PATH, O_WRONLY | O_CREAT | O_APPEND);
    if (fd <= 0) {
        printf("[AI] cannot open %s (fd=%d)\n", AI_MEMORY_PATH, fd);
        return -1;
    }

    while (written < length) {
        int result = write(fd, record + written, length - written);

        if (result <= 0) {
            close(fd);
            printf("[AI] memory write failed (%d)\n", result);
            return -1;
        }

        written += result;
    }

    close(fd);
    return written;
}

int ai_memory_read(char *buffer, int capacity)
{
    int fd;
    int total = 0;

    if (buffer == 0 || capacity < 2) {
        return -1;
    }

    buffer[0] = '\0';
    fd = open(AI_MEMORY_PATH, O_RDONLY);

    if (fd <= 0) {
        return -1;
    }

    while (total < capacity - 1) {
        int result = read(fd, buffer + total, capacity - total - 1);

        if (result <= 0) {
            break;
        }

        total += result;
    }

    close(fd);
    buffer[total] = '\0';
    return total;
}

void ai_memory_show(void)
{
    char buffer[256];
    int fd;
    int result;

    fd = open(AI_MEMORY_PATH, O_RDONLY);
    if (fd <= 0) {
        printf("[AI] no memory file yet (%s)\n", AI_MEMORY_PATH);
        return;
    }

    printf("\n--- AI memory ---\n");

    while ((result = read(fd, buffer, (int)sizeof(buffer) - 1)) > 0) {
        buffer[result] = '\0';
        printf("%s", buffer);
    }

    close(fd);
    printf("--- end memory ---\n");
}
