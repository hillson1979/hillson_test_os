#ifndef HILLSON_AI_EBPF_H
#define HILLSON_AI_EBPF_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AI_EBPF_VERSION "0.1.0"
#define AI_EBPF_MAX_INSNS 64U
#define AI_EBPF_REG_COUNT 6U

enum ai_ebpf_event_type {
    AI_EBPF_EVENT_SCHED_SWITCH = 1,
    AI_EBPF_EVENT_IRQ_ENTER = 2,
    AI_EBPF_EVENT_IRQ_EXIT = 3,
    AI_EBPF_EVENT_SYSCALL_ENTER = 4,
    AI_EBPF_EVENT_SYSCALL_EXIT = 5
};

enum ai_ebpf_opcode {
    AI_EBPF_OP_MOV_IMM = 1,
    AI_EBPF_OP_ADD_IMM,
    AI_EBPF_OP_AND_IMM,
    AI_EBPF_OP_JEQ_IMM,
    AI_EBPF_OP_JNE_IMM,
    AI_EBPF_OP_JGT_IMM,
    AI_EBPF_OP_JA,
    AI_EBPF_OP_EXIT
};

/*
 * Deliberately pointer-free instruction format.
 * All jumps are relative and must move forward.
 */
struct ai_ebpf_insn {
    uint8_t opcode;
    uint8_t dst;
    uint8_t reserved;
    int8_t offset;
    int32_t immediate;
};

struct ai_ebpf_event {
    uint32_t type;
    uint32_t cpu;
    uint32_t pid;
    uint32_t arg0;
    uint32_t arg1;
};

struct ai_ebpf_program {
    const struct ai_ebpf_insn *instructions;
    uint32_t instruction_count;
};

enum ai_ebpf_error {
    AI_EBPF_OK = 0,
    AI_EBPF_ERR_ARGUMENT = -1,
    AI_EBPF_ERR_TOO_LARGE = -2,
    AI_EBPF_ERR_OPCODE = -3,
    AI_EBPF_ERR_REGISTER = -4,
    AI_EBPF_ERR_JUMP = -5,
    AI_EBPF_ERR_FALLOFF = -6,
    AI_EBPF_ERR_STEPS = -7
};

/* Verify a bounded, pointer-free program before execution. */
int ai_ebpf_verify(const struct ai_ebpf_program *program);

/* Execute a verified program against one event. Returns 1=accept, 0=drop. */
int ai_ebpf_run(
    const struct ai_ebpf_program *program,
    const struct ai_ebpf_event *event,
    int *accepted
);

/* Run a self-test using synthetic events; this does not read kernel events. */
int ai_ebpf_selftest(void);

/* Report the VM and kernel-hook integration status. */
void ai_ebpf_report(void);

/* Drain one kernel syscall event: 1=event, 0=empty, negative=error. */
int ai_ebpf_read_kernel_event(struct ai_ebpf_event *event);

#ifdef __cplusplus
}
#endif

#endif
