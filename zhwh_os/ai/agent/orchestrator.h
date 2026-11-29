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
enum ai_orch_task_state { AI_ORCH_TASK_FREE=0, AI_ORCH_TASK_QUEUED, AI_ORCH_TASK_RUNNING, AI_ORCH_TASK_SUCCEEDED, AI_ORCH_TASK_FAILED, AI_ORCH_TASK_CANCELLED };
enum ai_orch_step_state { AI_ORCH_STEP_PENDING=0, AI_ORCH_STEP_RUNNING, AI_ORCH_STEP_SUCCEEDED, AI_ORCH_STEP_FAILED, AI_ORCH_STEP_SKIPPED };
typedef int (*ai_orch_agent_fn)(const char *, char *, uint32_t);
struct ai_orch_step { const char *agent_name; const char *input; };
struct ai_orch_task_info { uint32_t id,state,step_count,current_step; int last_error; char name[AI_ORCH_NAME_MAX]; char result[AI_ORCH_RESULT_MAX]; };
struct ai_orch_agent_info { char name[AI_ORCH_NAME_MAX]; char description[AI_ORCH_DESC_MAX]; };
void ai_orch_init(void);
int ai_orch_register_agent(const char *, const char *, ai_orch_agent_fn);
int ai_orch_submit_plan(const char *, const struct ai_orch_step *, uint32_t, uint32_t *);
int ai_orch_tick(void);
int ai_orch_cancel(uint32_t);
int ai_orch_get_task(uint32_t, struct ai_orch_task_info *);
int ai_orch_get_agent(uint32_t, struct ai_orch_agent_info *);
uint32_t ai_orch_agent_count(void);
uint32_t ai_orch_task_count(void);
#ifdef __cplusplus
}
#endif
#endif
