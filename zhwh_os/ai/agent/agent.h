#ifndef HILLSON_AI_AGENT_H
#define HILLSON_AI_AGENT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "../../user/libuser.h"

#define AI_AGENT_VERSION "0.1.0"
#define AI_LINE_MAX 192
#define AI_MEMORY_PATH "/ai_memory.log"

struct ai_mem_stats {
    uint32_t total_pages;
    uint32_t free_pages;
    uint32_t used_pages;
};

int ai_strlen(const char *s);
int ai_starts_with(const char *s, const char *prefix);
void ai_print_help(void);
void ai_print_status(void);
void ai_run_diagnostics(void);
int ai_get_mem_stats(struct ai_mem_stats *stats);
int ai_memory_append(const char *message);
int ai_memory_read(char *buffer, int capacity);
void ai_memory_show(void);

#ifdef __cplusplus
}
#endif

#endif
