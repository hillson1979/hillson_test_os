#ifndef HILLSON_KERNEL_EBPF_H
#define HILLSON_KERNEL_EBPF_H

#include <stdint.h>

#define HILLSON_EBPF_KERNEL_ABI 1U
#define HILLSON_EBPF_EVENT_QUEUE 64U

struct hillson_ebpf_event {
    uint32_t type;
    uint32_t cpu;
    uint32_t pid;
    uint32_t arg0;
    uint32_t arg1;
};

/* Returns 0 when the event was queued, -1 for a full/unavailable queue. */
int hillson_ebpf_emit(const struct hillson_ebpf_event *event);
int hillson_ebpf_read(struct hillson_ebpf_event *event);
void hillson_ebpf_init(void);

#endif
