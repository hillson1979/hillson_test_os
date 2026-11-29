#include "agent.h"

int ai_strlen(const char *s)
{
    int n = 0;
    if (!s) return 0;
    while (s[n]) ++n;
    return n;
}

int ai_starts_with(const char *s, const char *prefix)
{
    int i = 0;
    if (!s || !prefix) return 0;
    while (prefix[i]) {
        if (s[i] != prefix[i]) return 0;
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
    printf("  note <text>       Append a note to /ai_memory.log\n");
    printf("  memory            Display saved notes\n");
    printf("  model             Show inference backend status\n");
    printf("  exit              Exit the assistant\n\n");
}
