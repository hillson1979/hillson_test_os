#include "agent.h"

int ai_strlen(const char *s)
{
    int length = 0;

    if (s == 0) {
        return 0;
    }

    while (s[length] != '\0') {
        ++length;
    }

    return length;
}

int ai_starts_with(const char *s, const char *prefix)
{
    int i = 0;

    if (s == 0 || prefix == 0) {
        return 0;
    }

    while (prefix[i] != '\0') {
        if (s[i] != prefix[i]) {
            return 0;
        }

        ++i;
    }

    return 1;
}

void ai_print_help(void)
{
    printf("\nCommands:\n");
    printf("  help              Show this help\n");
    printf("  status            Show system memory status\n");
    printf("  diagnose          Run basic offline diagnostics\n");
    printf("  selftest          Test Agent round-robin scheduling\n");
    printf("  benchmark         Measure coarse yield throughput\n");
    printf("  interrupts        Show available IRQ telemetry\n");
    printf("  ebpf              Show eBPF-Lite status and run VM self-test\n");
    printf("  note <text>       Append a note to /ai_memory.log\n");
    printf("  memory            Display saved notes\n");
    printf("  model             Show inference backend status\n");
    printf("  server <IPv4>     Set Windows DeepSeek bridge (UDP 7778)\n");
    printf("  ask <question>    Ask DeepSeek through the Agent bridge\n");
    printf("  toolchain         Inspect USB GCC/LD package\n");
    printf("  build <source>    Check whether native build can run\n");
    printf("  exit              Exit the assistant\n\n");
}
