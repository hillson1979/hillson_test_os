#ifndef HILLSON_AI_AGENT_H
#define HILLSON_AI_AGENT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AI_AGENT_VERSION "0.7.0"
#define AI_LINE_MAX 192
#define AI_MEMORY_PATH "/ai_memory.log"

extern int printf(const char *fmt, ...);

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
int ai_model_start(void);
int ai_agent_remote_request(const char *bridge_ip, int bridge_port,
                            const char *prompt, char *answer, int capacity);
int deepseek_api_request(const char *bridge_ip, int bridge_port,
                         uint32_t request_id, const char *prompt,
                         char *answer, int answer_capacity);

#ifdef __cplusplus
}
#endif

#endif
