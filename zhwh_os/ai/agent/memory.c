#include "agent.h"
#include "../../user/libuser.h"

static int append_u32(char *dst, uint32_t value)
{
    char tmp[11];
    int n = 0, i;
    if (value == 0) {
        dst[0] = '0';
        return 1;
    }
    while (value && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (value % 10));
        value /= 10;
    }
    for (i = 0; i < n; ++i) dst[i] = tmp[n - i - 1];
    return n;
}

int ai_memory_append(const char *message)
{
    char record[AI_LINE_MAX + 32];
    int n = 0, i, fd, written = 0;
    uint32_t now = time_seconds();

    record[n++] = '[';
    n += append_u32(record + n, now);
    record[n++] = ']';
    record[n++] = ' ';
    for (i = 0; message && message[i] && n < (int)sizeof(record) - 2; ++i)
        record[n++] = message[i];
    record[n++] = '\n';

    fd = open(AI_MEMORY_PATH, O_WRONLY | O_CREAT | O_APPEND);
    if (fd == -1 || fd == 0) {
        printf("[AI] cannot open %s (fd=%d)\n", AI_MEMORY_PATH, fd);
        return -1;
    }
    while (written < n) {
        int rc = write(fd, record + written, n - written);
        if (rc <= 0) {
            close(fd);
            printf("[AI] memory write failed (%d)\n", rc);
            return -1;
        }
        written += rc;
    }
    close(fd);
    return written;
}

int ai_memory_read(char *buffer, int capacity)
{
    int fd, total = 0, rc;
    if (!buffer || capacity < 2) return -1;
    buffer[0] = '\0';
    fd = open(AI_MEMORY_PATH, O_RDONLY);
    if (fd == -1 || fd == 0) return -1;
    while (total < capacity - 1) {
        rc = read(fd, buffer + total, capacity - 1 - total);
        if (rc <= 0) break;
        total += rc;
    }
    close(fd);
    buffer[total] = '\0';
    return total;
}

void ai_memory_show(void)
{
    char buf[256];
    int fd = open(AI_MEMORY_PATH, O_RDONLY);
    int rc;
    if (fd == -1 || fd == 0) {
        printf("[AI] no memory file yet (%s)\n", AI_MEMORY_PATH);
        return;
    }
    printf("\n--- AI memory ---\n");
    while ((rc = read(fd, buf, (int)sizeof(buf) - 1)) > 0) {
        buf[rc] = '\0';
        printf("%s", buf);
    }
    close(fd);
    printf("--- end memory ---\n");
}
