#ifndef HILLSON_AI_ORCHESTRATOR_H
#define HILLSON_AI_ORCHESTRATOR_H

#include "agent.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AI_ORCH_MAX_AGENTS 8
#define AI_ORCH_MAX_TASKS 8
#define AI_ORCH_MAX_STEPS 8

#define AI_ORCH_NAME_MAX 24
#define AI_ORCH_DESC_MAX 64
#define AI_ORCH_INPUT_MAX 128
#define AI_ORCH_RESULT_MAX 160

enum ai_orch_error {
    AI_ORCH_OK = 0,
    AI_ORCH_ERR_INVALID = -1,
    AI_ORCH_ERR_EXISTS = -2,
    AI_ORCH_ERR_FULL = -3,
    AI_ORCH_ERR_NO_AGENT = -4,
    AI_ORCH_ERR_NOT_FOUND = -5,
    AI_ORCH_ERR_STATE = -6
};

enum ai_orch_task_state {
    AI_ORCH_TASK_FREE = 0,
    AI_ORCH_TASK_QUEUED,
    AI_ORCH_TASK_RUNNING,
    AI_ORCH_TASK_SUCCEEDED,
    AI_ORCH_TASK_FAILED,
    AI_ORCH_TASK_CANCELLED
};

enum ai_orch_step_state {
    AI_ORCH_STEP_PENDING = 0,
    AI_ORCH_STEP_RUNNING,
    AI_ORCH_STEP_SUCCEEDED,
    AI_ORCH_STEP_FAILED,
    AI_ORCH_STEP_SKIPPED
};

typedef int (*ai_orch_agent_fn)(
    const char *input,
    char *output,
    uint32_t output_capacity
);

struct ai_orch_step {
    const char *agent_name;
    const char *input;
};

struct ai_orch_task_info {
    uint32_t id;
    uint32_t state;
    uint32_t step_count;
    uint32_t current_step;
    int last_error;
    char name[AI_ORCH_NAME_MAX];
    char result[AI_ORCH_RESULT_MAX];
};

struct ai_orch_agent_info {
    char name[AI_ORCH_NAME_MAX];
    char description[AI_ORCH_DESC_MAX];
};

void ai_orch_init(void);

int ai_orch_register_agent(
    const char *name,
    const char *description,
    ai_orch_agent_fn handler
);

/* Execute one registered agent synchronously. The caller still applies any
 * remote-tool allowlist before dispatching untrusted model requests. */
int ai_orch_run_agent(
    const char *name,
    const char *input,
    char *output,
    uint32_t output_capacity
);

int ai_orch_submit_plan(
    const char *task_name,
    const struct ai_orch_step *steps,
    uint32_t step_count,
    uint32_t *task_id
);

/* Executes at most one Agent callback; call from the desktop event loop. */
int ai_orch_tick(void);

int ai_orch_cancel(uint32_t task_id);

int ai_orch_get_task(
    uint32_t task_id,
    struct ai_orch_task_info *info
);

int ai_orch_get_agent(
    uint32_t index,
    struct ai_orch_agent_info *info
);

uint32_t ai_orch_agent_count(void);
uint32_t ai_orch_task_count(void);

#ifdef __cplusplus
}
#endif

#endif
