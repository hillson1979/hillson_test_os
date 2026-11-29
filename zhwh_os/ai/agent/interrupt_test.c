#include "interrupt_test.h"
#include "../../user/libuser.h"

void ai_interrupt_report(void)
{
    printf("\n[Interrupt Observability]\n");
    printf("[INFO] User API has explicit MSI and E1000 interrupt test hooks.\n");
    printf("[INFO] Hooks are not invoked by this passive report.\n");
    printf("[MISSING] Generic per-IRQ counters and interrupt vector statistics.\n");
    printf("[MISSING] IRQ entry-to-handler latency timestamps.\n");
    printf("[MISSING] ISR start/end timestamps and maximum execution time.\n");
    printf("[MISSING] Deferred-work/EOI timing and interrupt storm counters.\n");
    printf("[LIMIT] RTC time_seconds() has one-second granularity; it cannot\n");
    printf("        measure microsecond-scale interrupt latency or ISR duration.\n");
    printf("[NEXT] Add read-only kernel telemetry, then feed snapshots to Agent.\n");
    printf("[SAFETY] No interrupt controller, device, or IRQ state was changed.\n");
}
