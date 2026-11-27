#ifndef GRAPHICS_TRACE_H
#define GRAPHICS_TRACE_H

/* Raw TSC units, 1024 cycles per unit. No assumed CPU frequency or libgcc. */
static inline unsigned int graphics_trace_clock(void) {
    unsigned int lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (lo >> 10) | (hi << 22);
}
#endif
