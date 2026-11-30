#include "agent.h"
#include "../../user/libuser.h"
#include "toolchain.h"
#include "selftest.h"
#include "benchmark.h"
#include "interrupt_test.h"
#include "ebpf.h"

static void read_line(char *buffer, int capacity)
{
    int length = 0;
    int character;

    if (buffer == 0 || capacity < 2) {
        return;
    }

    for (;;) {
        character = sys_getchar();

        if (character < 0) {
            continue;
        }

        if (character == '\r' || character == '\n') {
            sys_putchar('\n');
            break;
        }

        if (character == 8 || character == 127) {
            if (length > 0) {
                --length;
                sys_putchar('\b');
                sys_putchar(' ');
                sys_putchar('\b');
            }
            continue;
        }

        if (length < capacity - 1
            && character >= 32 && character <= 126) {
            buffer[length++] = (char)character;
            sys_putchar((char)character);
        }
    }

    buffer[length] = '\0';
}

static void show_model_status(void)
{
    printf("\n[Model Adapter]\n");
    printf("  Existing inference engine: ../inference/infer.c + transformer.c\n");
    printf("  Agent-to-model bridge: not connected in v0.1\n");
    printf("  Remote Ollama: requires a TCP/HTTP socket API; current user API\n");
    printf("                 exposes UDP helpers only. No false success is reported.\n");
}

int main(int argc, char **argv)
{
    char line[AI_LINE_MAX];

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

        if (line[0] == '\0') {
            continue;
        }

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
        } else if (ai_starts_with(line, "toolchain")) {
            (void)ai_toolchain_check();
        } else if (ai_starts_with(line, "build ")) {
            (void)ai_toolchain_build(line + 6);
        } else if (ai_starts_with(line, "selftest")) {
            (void)ai_selftest_run();
        } else if (ai_starts_with(line, "benchmark")) {
            (void)ai_benchmark_yield();
        } else if (ai_starts_with(line, "interrupts")) {
            ai_interrupt_report();
        } else if (ai_starts_with(line, "ebpf")) {
            ai_ebpf_report();
            (void)ai_ebpf_selftest();
        } else if (ai_starts_with(line, "note ")) {
            if (ai_memory_append(line + 5) >= 0) {
                printf("[AI] note saved to %s\n", AI_MEMORY_PATH);
            }
        } else if (ai_starts_with(line, "exit")) {
            printf("[AI] goodbye\n");
            break;
        } else {
            printf("[AI] unknown command. Type 'help'.\n");
        }

        yield();
    }

    return 0;
}
