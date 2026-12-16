#ifndef HILLSON_TTY_H
#define HILLSON_TTY_H

#include "types.h"
struct task_t;

#define TTY_MAX_COUNT 8
#define TTY_OUTPUT_CAPACITY 8192
#define TTY_LOG_CAPACITY 32768

int tty_create_for_current(void);
int tty_bind_current(int tty_id);
int tty_write_current(const char *data, uint32_t length);
int tty_read_output(int tty_id, char *data, uint32_t capacity);
int tty_save_log_current(void);
int tty_inherit(struct task_t *child, const struct task_t *parent);

#endif
