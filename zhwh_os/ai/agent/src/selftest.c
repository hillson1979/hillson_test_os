#include "selftest.h"
#include "orchestrator.h"
#include "../../../user/libuser.h"

#define AI_SELFTEST_STEPS 8
#define AI_SELFTEST_EXPECTED (AI_SELFTEST_STEPS * 2)

static char g_schedule_trace[AI_SELFTEST_EXPECTED + 1];
static uint32_t g_schedule_count;

static int selftest_agent(
    const char *input,
    char *output,
    uint32_t output_capacity
)
{
    if (input == 0 || output == 0 || output_capacity < 3) {
        return -1;
    }

    if (g_schedule_count >= AI_SELFTEST_EXPECTED) {
        return -2;
    }

    g_schedule_trace[g_schedule_count++] = input[0];
    output[0] = 'o';
    output[1] = 'k';
    output[2] = '\0';
    return 0;
}

static int test_round_robin_inner(void)
{
    struct ai_orch_step plan_a[AI_SELFTEST_STEPS];
    struct ai_orch_step plan_b[AI_SELFTEST_STEPS];
    struct ai_orch_task_info info_a;
    struct ai_orch_task_info info_b;
    uint32_t id_a = 0;
    uint32_t id_b = 0;
    uint32_t i;

    g_schedule_count = 0;
    g_schedule_trace[0] = '\0';

    if (ai_orch_register_agent(
            "selftest",
            "Round-robin scheduler test",
            selftest_agent) != AI_ORCH_OK) {
        return -1;
    }

    for (i = 0; i < AI_SELFTEST_STEPS; ++i) {
        plan_a[i].agent_name = "selftest";
        plan_a[i].input = "A";
        plan_b[i].agent_name = "selftest";
        plan_b[i].input = "B";
    }

    if (ai_orch_submit_plan(
            "selftest-A",
            plan_a,
            AI_SELFTEST_STEPS,
            &id_a) != AI_ORCH_OK) {
        return -2;
    }

    if (ai_orch_submit_plan(
            "selftest-B",
            plan_b,
            AI_SELFTEST_STEPS,
            &id_b) != AI_ORCH_OK) {
        return -3;
    }

    for (i = 0; i < AI_SELFTEST_EXPECTED; ++i) {
        if (ai_orch_tick() <= 0) {
            return -4;
        }
    }

    g_schedule_trace[g_schedule_count] = '\0';

    if (g_schedule_count != AI_SELFTEST_EXPECTED) {
        return -5;
    }

    for (i = 0; i < AI_SELFTEST_EXPECTED; ++i) {
        char expected = (i & 1U) == 0 ? 'A' : 'B';

        if (g_schedule_trace[i] != expected) {
            return -6;
        }
    }

    if (ai_orch_get_task(id_a, &info_a) != AI_ORCH_OK
        || ai_orch_get_task(id_b, &info_b) != AI_ORCH_OK) {
        return -7;
    }

    if (info_a.state != AI_ORCH_TASK_SUCCEEDED
        || info_b.state != AI_ORCH_TASK_SUCCEEDED
        || info_a.current_step != AI_SELFTEST_STEPS
        || info_b.current_step != AI_SELFTEST_STEPS) {
        return -8;
    }

    return 0;
}

/*
 * The orchestrator is a global singleton without snapshot/restore.
 * Run only when empty, then reset it again so this test is repeatable.
 */
static int test_round_robin(void)
{
    int result;

    if (ai_orch_agent_count() != 0 || ai_orch_task_count() != 0) {
        printf("[Self-Test] refusing to reset a non-empty orchestrator\n");
        return -9;
    }

    ai_orch_init();
    result = test_round_robin_inner();
    ai_orch_init();
    return result;
}

int ai_selftest_run(void)
{
    int result;

    printf("\n[Self-Test] Agent scheduler checks\n");
    printf("[Self-Test] two tasks, %u steps each\n",
           (unsigned int)AI_SELFTEST_STEPS);

    result = test_round_robin();

    if (result == 0) {
        printf("[PASS] round-robin alternation and task completion\n");
        printf("[Self-Test] callbacks=%u, trace=%s\n",
               (unsigned int)g_schedule_count,
               g_schedule_trace);
    } else {
        printf("[FAIL] scheduler test error=%d\n", result);
    }

    printf("[Self-Test] scope: Agent orchestrator only; not kernel scheduling\n");
    return result;
}
