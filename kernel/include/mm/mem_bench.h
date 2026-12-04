#ifndef EASTOS_MEM_BENCH_H
#define EASTOS_MEM_BENCH_H
#include <kernel/types.h>

/* QEMU virt 的时间基准是 10 MHz。使用内存屏障约束被测操作与计时的顺序。 */
static inline u64 mem_bench_tick(void) {
    u64 ticks;
    __asm__ volatile("rdtime %0" : "=r"(ticks) :: "memory");
    return ticks;
}

struct mem_latency {
    u64 count, total, min, max;
};
static inline void mem_latency_add(struct mem_latency *s, u64 elapsed) {
    if (!s->count || elapsed < s->min) s->min = elapsed;
    if (elapsed > s->max) s->max = elapsed;
    ++s->count;
    s->total += elapsed;
}

void mem_allocator_benchmark(void);
void user_mem_fault_benchmark(const char *name);
void user_mem_observe(const char *name, bool single_page_only);
void user_mem_reclaim_check(void);
#endif
