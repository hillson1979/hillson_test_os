#include "orchestrator.h"

struct agent_slot {
    int used;
    char name[AI_ORCH_NAME_MAX];
    char description[AI_ORCH_DESC_MAX];
    ai_orch_agent_fn handler;
};

struct step_slot {
    char agent_name[AI_ORCH_NAME_MAX];
    char input[AI_ORCH_INPUT_MAX];
    uint32_t state;
};

struct task_slot {
    int used;
    uint32_t id;
    uint32_t state;
    uint32_t step_count;
    uint32_t current_step;
    int last_error;
    char name[AI_ORCH_NAME_MAX];
    char result[AI_ORCH_RESULT_MAX];
    struct step_slot steps[AI_ORCH_MAX_STEPS];
};

static struct agent_slot g_agents[AI_ORCH_MAX_AGENTS];
static struct task_slot g_tasks[AI_ORCH_MAX_TASKS];
static uint32_t g_next_id = 1;
static uint32_t g_agent_count;
static uint32_t g_task_count;
static uint32_t g_schedule_cursor;

static void string_copy(char *dst, uint32_t capacity, const char *src)
{
    uint32_t i = 0;

    if (dst == 0 || capacity == 0) {
        return;
    }

    if (src != 0) {
        while (src[i] != '\0' && i + 1 < capacity) {
            dst[i] = src[i];
            ++i;
        }
    }

    dst[i] = '\0';
}

static int string_equal(const char *left, const char *right)
{
    uint32_t i = 0;

    if (left == 0 || right == 0) {
        return 0;
    }

    while (left[i] != '\0' && right[i] != '\0'
           && left[i] == right[i]) {
        ++i;
    }

    return left[i] == '\0' && right[i] == '\0';
}

static struct agent_slot *agent_find(const char *name)
{
    uint32_t i;

    for (i = 0; i < AI_ORCH_MAX_AGENTS; ++i) {
        if (g_agents[i].used
            && string_equal(g_agents[i].name, name)) {
            return &g_agents[i];
        }
    }

    return 0;
}

static struct task_slot *task_find(uint32_t task_id)
{
    uint32_t i;

    for (i = 0; i < AI_ORCH_MAX_TASKS; ++i) {
        if (g_tasks[i].used && g_tasks[i].id == task_id) {
            return &g_tasks[i];
        }
    }

    return 0;
}

void ai_orch_init(void)
{
    uint32_t i;
    uint32_t j;

    for (i = 0; i < AI_ORCH_MAX_AGENTS; ++i) {
        g_agents[i].used = 0;
        g_agents[i].handler = 0;
        g_agents[i].name[0] = '\0';
        g_agents[i].description[0] = '\0';
    }

    for (i = 0; i < AI_ORCH_MAX_TASKS; ++i) {
        g_tasks[i].used = 0;
        g_tasks[i].id = 0;
        g_tasks[i].state = AI_ORCH_TASK_FREE;
        g_tasks[i].step_count = 0;
        g_tasks[i].current_step = 0;
        g_tasks[i].last_error = 0;
        g_tasks[i].name[0] = '\0';
        g_tasks[i].result[0] = '\0';

        for (j = 0; j < AI_ORCH_MAX_STEPS; ++j) {
            g_tasks[i].steps[j].state = AI_ORCH_STEP_PENDING;
        }
    }

    g_next_id = 1;
    g_agent_count = 0;
    g_task_count = 0;
    g_schedule_cursor = 0;
}

int ai_orch_register_agent(
    const char *name,
    const char *description,
    ai_orch_agent_fn handler
)
{
    uint32_t i;

    if (name == 0 || name[0] == '\0' || handler == 0) {
        return AI_ORCH_ERR_INVALID;
    }

    if (agent_find(name) != 0) {
        return AI_ORCH_ERR_EXISTS;
    }

    for (i = 0; i < AI_ORCH_MAX_AGENTS; ++i) {
        if (!g_agents[i].used) {
            g_agents[i].used = 1;
            g_agents[i].handler = handler;
            string_copy(g_agents[i].name, AI_ORCH_NAME_MAX, name);
            string_copy(
                g_agents[i].description,
                AI_ORCH_DESC_MAX,
                description
            );
            ++g_agent_count;
            return AI_ORCH_OK;
        }
    }

    return AI_ORCH_ERR_FULL;
}

int ai_orch_run_agent(
    const char *name,
    const char *input,
    char *output,
    uint32_t output_capacity
)
{
    struct agent_slot *agent;
    int result;

    if (name == 0 || output == 0 || output_capacity == 0) {
        return AI_ORCH_ERR_INVALID;
    }
    agent = agent_find(name);
    if (agent == 0 || agent->handler == 0) {
        return AI_ORCH_ERR_NO_AGENT;
    }
    output[0] = '\0';
    result = agent->handler(input != 0 ? input : "", output,
                            output_capacity);
    output[output_capacity - 1] = '\0';
    return result;
}

int ai_orch_submit_plan(
    const char *task_name,
    const struct ai_orch_step *steps,
    uint32_t step_count,
    uint32_t *task_id
)
{
    uint32_t i;
    uint32_t j;
    struct task_slot *task = 0;

    if (steps == 0 || step_count == 0
        || step_count > AI_ORCH_MAX_STEPS) {
        return AI_ORCH_ERR_INVALID;
    }

    for (i = 0; i < step_count; ++i) {
        if (steps[i].agent_name == 0
            || agent_find(steps[i].agent_name) == 0) {
            return AI_ORCH_ERR_NO_AGENT;
        }
    }

    for (i = 0; i < AI_ORCH_MAX_TASKS; ++i) {
        if (!g_tasks[i].used
            || g_tasks[i].state == AI_ORCH_TASK_SUCCEEDED
            || g_tasks[i].state == AI_ORCH_TASK_FAILED
            || g_tasks[i].state == AI_ORCH_TASK_CANCELLED) {
            task = &g_tasks[i];
            break;
        }
    }

    if (task == 0) {
        return AI_ORCH_ERR_FULL;
    }

    task->used = 1;
    task->id = g_next_id++;
    if (g_next_id == 0) {
        g_next_id = 1;
    }

    task->state = AI_ORCH_TASK_QUEUED;
    task->step_count = step_count;
    task->current_step = 0;
    task->last_error = 0;
    string_copy(task->name, AI_ORCH_NAME_MAX,
                task_name != 0 ? task_name : "task");
    task->result[0] = '\0';

    for (j = 0; j < AI_ORCH_MAX_STEPS; ++j) {
        task->steps[j].state = j < step_count
            ? AI_ORCH_STEP_PENDING : AI_ORCH_STEP_SKIPPED;
        task->steps[j].agent_name[0] = '\0';
        task->steps[j].input[0] = '\0';

        if (j < step_count) {
            string_copy(
                task->steps[j].agent_name,
                AI_ORCH_NAME_MAX,
                steps[j].agent_name
            );
            string_copy(
                task->steps[j].input,
                AI_ORCH_INPUT_MAX,
                steps[j].input
            );
        }
    }

    if (task_id != 0) {
        *task_id = task->id;
    }

    ++g_task_count;
    return AI_ORCH_OK;
}

/*
 * Round-robin scheduling prevents the first long workflow from starving
 * tasks submitted later. One call executes no more than one Agent callback.
 */
int ai_orch_tick(void)
{
    uint32_t offset;
    uint32_t index;
    struct task_slot *task = 0;
    struct agent_slot *agent;
    struct step_slot *step;
    char output[AI_ORCH_RESULT_MAX];
    int result;

    for (offset = 0; offset < AI_ORCH_MAX_TASKS; ++offset) {
        index = (g_schedule_cursor + offset) % AI_ORCH_MAX_TASKS;

        if (g_tasks[index].used
            && (g_tasks[index].state == AI_ORCH_TASK_QUEUED
                || g_tasks[index].state == AI_ORCH_TASK_RUNNING)) {
            task = &g_tasks[index];
            g_schedule_cursor = (index + 1) % AI_ORCH_MAX_TASKS;
            break;
        }
    }

    if (task == 0) {
        return 0;
    }

    task->state = AI_ORCH_TASK_RUNNING;

    if (task->current_step >= task->step_count) {
        task->state = AI_ORCH_TASK_SUCCEEDED;
        return 1;
    }

    step = &task->steps[task->current_step];
    agent = agent_find(step->agent_name);

    if (agent == 0 || agent->handler == 0) {
        task->last_error = AI_ORCH_ERR_NO_AGENT;
        step->state = AI_ORCH_STEP_FAILED;
        task->state = AI_ORCH_TASK_FAILED;
        string_copy(
            task->result,
            AI_ORCH_RESULT_MAX,
            "agent unavailable"
        );
        return AI_ORCH_ERR_NO_AGENT;
    }

    output[0] = '\0';
    step->state = AI_ORCH_STEP_RUNNING;
    result = agent->handler(step->input, output, AI_ORCH_RESULT_MAX);

    if (result != 0) {
        task->last_error = result;
        step->state = AI_ORCH_STEP_FAILED;
        task->state = AI_ORCH_TASK_FAILED;
        string_copy(
            task->result,
            AI_ORCH_RESULT_MAX,
            output[0] != '\0' ? output : "agent step failed"
        );
        return result;
    }

    step->state = AI_ORCH_STEP_SUCCEEDED;
    string_copy(task->result, AI_ORCH_RESULT_MAX, output);
    ++task->current_step;

    if (task->current_step >= task->step_count) {
        task->state = AI_ORCH_TASK_SUCCEEDED;
    }

    return 1;
}

int ai_orch_cancel(uint32_t task_id)
{
    struct task_slot *task = task_find(task_id);

    if (task == 0) {
        return AI_ORCH_ERR_NOT_FOUND;
    }

    if (task->state == AI_ORCH_TASK_SUCCEEDED
        || task->state == AI_ORCH_TASK_FAILED
        || task->state == AI_ORCH_TASK_CANCELLED) {
        return AI_ORCH_ERR_STATE;
    }

    task->state = AI_ORCH_TASK_CANCELLED;
    return AI_ORCH_OK;
}

int ai_orch_get_task(
    uint32_t task_id,
    struct ai_orch_task_info *info
)
{
    struct task_slot *task = task_find(task_id);

    if (task == 0 || info == 0) {
        return AI_ORCH_ERR_NOT_FOUND;
    }

    info->id = task->id;
    info->state = task->state;
    info->step_count = task->step_count;
    info->current_step = task->current_step;
    info->last_error = task->last_error;
    string_copy(info->name, AI_ORCH_NAME_MAX, task->name);
    string_copy(info->result, AI_ORCH_RESULT_MAX, task->result);

    return AI_ORCH_OK;
}

int ai_orch_get_agent(
    uint32_t index,
    struct ai_orch_agent_info *info
)
{
    uint32_t i;
    uint32_t found = 0;

    if (info == 0) {
        return AI_ORCH_ERR_INVALID;
    }

    for (i = 0; i < AI_ORCH_MAX_AGENTS; ++i) {
        if (!g_agents[i].used) {
            continue;
        }

        if (found == index) {
            string_copy(info->name, AI_ORCH_NAME_MAX, g_agents[i].name);
            string_copy(
                info->description,
                AI_ORCH_DESC_MAX,
                g_agents[i].description
            );
            return AI_ORCH_OK;
        }

        ++found;
    }

    return AI_ORCH_ERR_NOT_FOUND;
}

uint32_t ai_orch_agent_count(void)
{
    return g_agent_count;
}

uint32_t ai_orch_task_count(void)
{
    return g_task_count;
}
