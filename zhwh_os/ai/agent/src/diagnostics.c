#include "agent.h"
#include "../../../user/libuser.h"

int ai_get_mem_stats(struct ai_mem_stats *stats)
{
    int result;

    if (stats == 0) {
        return -1;
    }

    __asm__ volatile (
        "int $0x80"
        : "=a"(result)
        : "0"(SYS_GET_MEM_STATS), "b"(stats)
        : "ecx", "edx", "memory"
    );

    return result;
}

void ai_print_status(void)
{
    struct ai_mem_stats stats;

    printf("\n[Hillson AI] version %s\n", AI_AGENT_VERSION);
    printf("[Hillson AI] system clock: %u seconds since midnight (RTC)\n",
           time_seconds());

    if (ai_get_mem_stats(&stats) == 0) {
        printf("[System] pages total=%u free=%u used=%u\n",
               stats.total_pages,
               stats.free_pages,
               stats.used_pages);
        printf("[System] page size assumed by diagnostic display: 4096 bytes\n");
    } else {
        printf("[System] memory statistics syscall failed\n");
    }
}

void ai_run_diagnostics(void)
{
    struct ai_mem_stats stats;

    printf("\n[AI Diagnostic] offline checks started\n");

    if (ai_get_mem_stats(&stats) != 0) {
        printf("[WARN] SYS_GET_MEM_STATS unavailable or failed\n");
        (void)ai_memory_append(
            "diagnostic: memory statistics syscall failed"
        );
        return;
    }

    printf("[OK] memory statistics syscall responded\n");
    printf("     total pages: %u\n", stats.total_pages);
    printf("     free pages : %u\n", stats.free_pages);
    printf("     used pages : %u\n", stats.used_pages);

    if (stats.total_pages == 0) {
        printf("[WARN] allocator reports zero total pages\n");
        (void)ai_memory_append(
            "diagnostic warning: zero total memory pages"
        );
    } else if (stats.free_pages < stats.total_pages / 10U) {
        printf("[WARN] free memory is below 10%% of managed pages\n");
        (void)ai_memory_append(
            "diagnostic warning: free memory below 10 percent"
        );
    } else {
        printf("[OK] free memory is at least 10%% of managed pages\n");
        (void)ai_memory_append("diagnostic: memory check passed");
    }

    printf("[AI Diagnostic] completed. No hardware state was modified.\n");
}
