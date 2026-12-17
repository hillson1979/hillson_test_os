#include "benchmark.h"
#include "../../../user/libuser.h"

#define AI_BENCHMARK_SAMPLES 3U
#define AI_BENCHMARK_MAX_POLLS 5000000U
#define AI_SECONDS_PER_DAY 86400U

static uint32_t elapsed_seconds(uint32_t start, uint32_t end)
{
    if (end >= start) {
        return end - start;
    }

    return (AI_SECONDS_PER_DAY - start) + end;
}

static int wait_for_next_second(uint32_t start, uint32_t *polls)
{
    uint32_t count = 0;

    while (time_seconds() == start) {
        if (++count >= AI_BENCHMARK_MAX_POLLS) {
            return -1;
        }

        yield();
    }

    if (polls != 0) {
        *polls = count;
    }

    return 0;
}

int ai_benchmark_yield(void)
{
    uint32_t samples[AI_BENCHMARK_SAMPLES];
    uint32_t sample;
    uint32_t minimum = 0xFFFFFFFFU;
    uint32_t maximum = 0;
    uint32_t total = 0;

    printf("\n[Benchmark] yield throughput\n");
    printf("[Benchmark] timer: time_seconds() (RTC, one-second resolution)\n");
    printf("[Benchmark] each sample counts yield calls during one RTC second\n");

    for (sample = 0; sample < AI_BENCHMARK_SAMPLES; ++sample) {
        uint32_t start = time_seconds();
        uint32_t polls = 0;
        uint32_t end;
        uint32_t elapsed;

        if (wait_for_next_second(start, 0) != 0) {
            printf("[ERROR] RTC did not advance; benchmark aborted\n");
            return -1;
        }

        start = time_seconds();

        if (wait_for_next_second(start, &polls) != 0) {
            printf("[ERROR] RTC did not advance; benchmark aborted\n");
            return -2;
        }

        end = time_seconds();
        elapsed = elapsed_seconds(start, end);

        if (elapsed == 0) {
            printf("[ERROR] invalid RTC interval\n");
            return -3;
        }

        samples[sample] = polls / elapsed;
        total += samples[sample];

        if (samples[sample] < minimum) {
            minimum = samples[sample];
        }

        if (samples[sample] > maximum) {
            maximum = samples[sample];
        }

        printf("[Benchmark] sample %u: %u yield calls/second (coarse)\n",
               (unsigned int)(sample + 1U),
               (unsigned int)samples[sample]);
    }

    printf("[Benchmark] average=%u min=%u max=%u yield calls/second\n",
           (unsigned int)(total / AI_BENCHMARK_SAMPLES),
           (unsigned int)minimum,
           (unsigned int)maximum);
    printf("[Benchmark] NOT a context-switch latency measurement\n");
    printf("[Benchmark] RTC granularity and system load affect the result\n");

    return 0;
}
