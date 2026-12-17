#include "ebpf.h"
#include "../../../user/libuser.h"


static int is_conditional_jump(uint8_t opcode)
{
    return opcode == AI_EBPF_OP_JEQ_IMM
        || opcode == AI_EBPF_OP_JNE_IMM
        || opcode == AI_EBPF_OP_JGT_IMM;
}

static int is_valid_register(uint8_t reg)
{
    return reg < AI_EBPF_REG_COUNT;
}

int ai_ebpf_verify(const struct ai_ebpf_program *program)
{
    uint32_t pc;

    if (program == 0 || program->instructions == 0
        || program->instruction_count == 0) {
        return AI_EBPF_ERR_ARGUMENT;
    }

    if (program->instruction_count > AI_EBPF_MAX_INSNS) {
        return AI_EBPF_ERR_TOO_LARGE;
    }

    if (program->instructions[program->instruction_count - 1U].opcode
        != AI_EBPF_OP_EXIT) {
        return AI_EBPF_ERR_FALLOFF;
    }

    for (pc = 0; pc < program->instruction_count; ++pc) {
        const struct ai_ebpf_insn *insn = &program->instructions[pc];
        int32_t target;

        switch (insn->opcode) {
        case AI_EBPF_OP_MOV_IMM:
        case AI_EBPF_OP_ADD_IMM:
        case AI_EBPF_OP_AND_IMM:
            if (!is_valid_register(insn->dst)) {
                return AI_EBPF_ERR_REGISTER;
            }
            break;

        case AI_EBPF_OP_JEQ_IMM:
        case AI_EBPF_OP_JNE_IMM:
        case AI_EBPF_OP_JGT_IMM:
            if (!is_valid_register(insn->dst)) {
                return AI_EBPF_ERR_REGISTER;
            }
            /* No backward branches: loops are not part of this subset. */
            if (insn->offset < 0) {
                return AI_EBPF_ERR_JUMP;
            }
            target = (int32_t)pc + 1 + insn->offset;
            if (target < 0 || target >= (int32_t)program->instruction_count) {
                return AI_EBPF_ERR_JUMP;
            }
            break;

        case AI_EBPF_OP_JA:
            if (insn->offset < 0) {
                return AI_EBPF_ERR_JUMP;
            }
            target = (int32_t)pc + 1 + insn->offset;
            if (target < 0 || target >= (int32_t)program->instruction_count) {
                return AI_EBPF_ERR_JUMP;
            }
            break;

        case AI_EBPF_OP_EXIT:
            break;

        default:
            return AI_EBPF_ERR_OPCODE;
        }

        if (is_conditional_jump(insn->opcode)
            && pc + 1U >= program->instruction_count) {
            return AI_EBPF_ERR_FALLOFF;
        }
    }

    return AI_EBPF_OK;
}

int ai_ebpf_run(
    const struct ai_ebpf_program *program,
    const struct ai_ebpf_event *event,
    int *accepted
)
{
    uint64_t registers[AI_EBPF_REG_COUNT] = {0};
    uint32_t pc = 0;
    uint32_t steps = 0;

    if (event == 0 || accepted == 0) {
        return AI_EBPF_ERR_ARGUMENT;
    }

    *accepted = 0;

    {
        int verify_result = ai_ebpf_verify(program);

        if (verify_result != AI_EBPF_OK) {
            return verify_result;
        }
    }

    registers[1] = event->type;
    registers[2] = event->cpu;
    registers[3] = event->pid;
    registers[4] = event->arg0;
    registers[5] = event->arg1;

    while (pc < program->instruction_count
           && steps < program->instruction_count) {
        const struct ai_ebpf_insn *insn = &program->instructions[pc];
        uint64_t immediate = (uint64_t)(int64_t)insn->immediate;
        int take_jump = 0;

        ++steps;

        switch (insn->opcode) {
        case AI_EBPF_OP_MOV_IMM:
            registers[insn->dst] = immediate;
            ++pc;
            break;

        case AI_EBPF_OP_ADD_IMM:
            registers[insn->dst] += immediate;
            ++pc;
            break;

        case AI_EBPF_OP_AND_IMM:
            registers[insn->dst] &= immediate;
            ++pc;
            break;

        case AI_EBPF_OP_JEQ_IMM:
            take_jump = registers[insn->dst] == immediate;
            pc += take_jump ? (uint32_t)(1 + insn->offset) : 1U;
            break;

        case AI_EBPF_OP_JNE_IMM:
            take_jump = registers[insn->dst] != immediate;
            pc += take_jump ? (uint32_t)(1 + insn->offset) : 1U;
            break;

        case AI_EBPF_OP_JGT_IMM:
            take_jump = registers[insn->dst] > immediate;
            pc += take_jump ? (uint32_t)(1 + insn->offset) : 1U;
            break;

        case AI_EBPF_OP_JA:
            pc += (uint32_t)(1 + insn->offset);
            break;

        case AI_EBPF_OP_EXIT:
            *accepted = registers[0] != 0;
            return AI_EBPF_OK;

        default:
            return AI_EBPF_ERR_OPCODE;
        }
    }

    return AI_EBPF_ERR_STEPS;
}

int ai_ebpf_selftest(void)
{
    /*
     * if event.type == IRQ_ENTER then accept, otherwise drop.
     * R1 is preloaded with event.type; R0 is the return value.
     */
    static const struct ai_ebpf_insn filter[] = {
        { AI_EBPF_OP_JEQ_IMM, 1, 0, 1, AI_EBPF_EVENT_IRQ_ENTER },
        { AI_EBPF_OP_EXIT, 0, 0, 0, 0 },
        { AI_EBPF_OP_MOV_IMM, 0, 0, 0, 1 },
        { AI_EBPF_OP_EXIT, 0, 0, 0, 0 }
    };
    struct ai_ebpf_program program;
    struct ai_ebpf_event event;
    int accepted = 0;
    int result;

    program.instructions = filter;
    program.instruction_count = sizeof(filter) / sizeof(filter[0]);

    result = ai_ebpf_verify(&program);
    if (result != AI_EBPF_OK) {
        printf("[eBPF-Lite] verifier rejected test program: %d\n", result);
        return result;
    }

    event.type = AI_EBPF_EVENT_IRQ_ENTER;
    event.cpu = 0;
    event.pid = 1;
    event.arg0 = 32;
    event.arg1 = 0;

    result = ai_ebpf_run(&program, &event, &accepted);
    if (result != AI_EBPF_OK || accepted != 1) {
        printf("[eBPF-Lite] FAIL: IRQ event should be accepted\n");
        return -1;
    }

    event.type = AI_EBPF_EVENT_SCHED_SWITCH;
    result = ai_ebpf_run(&program, &event, &accepted);
    if (result != AI_EBPF_OK || accepted != 0) {
        printf("[eBPF-Lite] FAIL: scheduler event should be filtered\n");
        return -2;
    }

    printf("[eBPF-Lite] PASS: verifier, interpreter, event filter\n");
    printf("[eBPF-Lite] VM filter validation uses synthetic IRQ/scheduler test events\n");
    return 0;
}

void ai_ebpf_report(void)
{
    printf("\n[Hillson eBPF-Lite %s]\n", AI_EBPF_VERSION);
    printf("[OK] Bounded bytecode verifier and interpreter available\n");
    printf("[OK] Forward-only branches; instruction limit=%u\n",
           (unsigned int)AI_EBPF_MAX_INSNS);
    printf("[OK] Event ABI: sched, IRQ enter/exit, syscall enter/exit\n");
    printf("[OK] Kernel syscall-entry event queue available to the Agent\n");
    printf("[NOT CONNECTED] eBPF bytecode execution inside kernel hooks\n");
    printf("[NOT IMPLEMENTED] Maps, ring buffer, helper calls, JIT compiler\n");
    printf("[SAFETY] No arbitrary memory access, pointers, or backward loops\n");
    printf("[SCOPE] User-space VM prototype; not yet a kernel eBPF runtime\n");
}

int ai_ebpf_read_kernel_event(struct ai_ebpf_event *event)
{
    int result;
    if (!event) return AI_EBPF_ERR_ARGUMENT;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(96), "b"(event)
                     : "memory", "cc");
    return result;
}
