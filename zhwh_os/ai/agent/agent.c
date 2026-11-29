#include "agent.h"
#include "../../user/libuser.h"

static void read_line(char *buf, int cap)
{
    int n = 0;
    int c;
    if (!buf || cap < 2) return;
    for (;;) {
        c = sys_getchar();
        if (c < 0) continue;
        if (c == '\r' || c == '\n') {
            sys_putchar('\n');
            break;
        }
        if (c == 8 || c == 127) {
            if (n > 0) {
                --n;
                sys_putchar('\b');
                sys_putchar(' ');
                sys_putchar('\b');
            }
            continue;
        }
        if (n < cap - 1 && c >= 32 && c <= 126) {
            buf[n++] = (char)c;
            sys_putchar((char)c);
        }
    }
    buf[n] = '\0';
}

static void show_model_status(void)
{
    printf("\n[Model Adapter]\n");
    printf("  Existing inference engine: ../infer.c + transformer.c\n");
    printf("  Agent-to-model bridge: not connected in v0.1\n");
    printf("  Remote Ollama: requires a TCP/HTTP socket API; current user API\n");
    printf("                 exposes UDP helpers only. No false success is reported.\n");
}

int main(int argc, char **argv)
{
    char line[AI_LINE_MAX];
    int i;
    (void)argc;
    (void)argv;

    printf("\n====================================\n");
    printf(" Hillson OS AI Assistant v%s\n", AI_AGENT_VERSION);
    printf(" Native i386 user-space agent\n");
    printf("====================================\n");
    printf("Type 'help' for commands.\n");

    for (;;) {
        printf("\nhillson-ai> ");
        read_line(line, sizeof(line));

        if (line[0] == '\0') continue;
        if (ai_starts_with(line, "help")) {
            ai_print_help();
        } else if (ai_starts_with(line, "status")) {
            ai_print_status();
        } else if (ai_starts_with(line, "diagnose")) {
            ai_run_diagnostics();
        } else if (ai_starts_with(line, "memory")) {
            ai_memory_show();
        } else if (ai_starts_with(line, "model")) {
            show_model_status();
        } else if (ai_starts_with(line, "note ")) {
            if (ai_memory_append(line + 5) >= 0)
                printf("[AI] note saved to %s\n", AI_MEMORY_PATH);
        } else if (ai_starts_with(line, "exit")) {
            printf("[AI] goodbye\n");
            break;
        } else {
            printf("[AI] unknown command. Type 'help'.\n");
        }
        for (i = 0; i < 1; ++i) yield();
    }
    return 0;
}
