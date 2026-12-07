#include "ebpf_kernel.h"

static struct hillson_ebpf_event queue[HILLSON_EBPF_EVENT_QUEUE];
static uint32_t read_index;
static uint32_t write_index;

void hillson_ebpf_init(void)
{
    read_index = 0;
    write_index = 0;
}

int hillson_ebpf_emit(const struct hillson_ebpf_event *event)
{
    uint32_t next;
    if (!event) return -1;
    next = (write_index + 1U) % HILLSON_EBPF_EVENT_QUEUE;
    /* Keep the newest telemetry when consumers lag behind. */
    if (next == read_index)
        read_index = (read_index + 1U) % HILLSON_EBPF_EVENT_QUEUE;
    queue[write_index] = *event;
    write_index = next;
    return 0;
}

int hillson_ebpf_read(struct hillson_ebpf_event *event)
{
    if (!event || read_index == write_index) return -1;
    *event = queue[read_index];
    read_index = (read_index + 1U) % HILLSON_EBPF_EVENT_QUEUE;
    return 0;
}
