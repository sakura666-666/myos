/* 物理页分配基准：用正常分配器构造有界压力，不更改分配策略。 */
#include <console/printk.h>
#include <mm/mem_bench.h>
#include <mm/page.h>

enum { BATCH = 16, BATCHES = 16 };
struct held_page { struct held_page *next; };

static void emit_latency(unsigned pressure, const char *op, const struct mem_latency *s) {
    printk("[membench-alloc] pressure=%u op=%s n=%lu min=%lu max=%lu total=%lu\n",
           pressure, op, s->count, s->min, s->max, s->total);
}

void mem_allocator_benchmark(void) {
    static const unsigned bands[] = {0, 25, 50, 75};
    struct held_page *held = NULL;
    usize baseline = page_free_count(), occupied = 0;
    bool valid = baseline >= 128;
    struct mem_latency clock = {0};
    for (unsigned i = 0; i < BATCHES * BATCH; ++i) {
        u64 start = mem_bench_tick();
        u64 end = mem_bench_tick();
        mem_latency_add(&clock, end - start);
    }
    emit_latency(0, "clock", &clock);

    for (unsigned level = 0; valid && level < sizeof(bands) / sizeof(bands[0]); ++level) {
        unsigned pressure = bands[level];
        usize target = baseline * pressure / 100;
        while (occupied < target) {
            struct held_page *page = page_alloc();
            if (!page) { valid = false; break; }
            page->next = held;
            held = page;
            ++occupied;
        }
        if (!valid) break;
        usize free_before = page_free_count();
        struct mem_latency alloc = {0}, release = {0};
        for (unsigned batch = 0; valid && batch < BATCHES; ++batch) {
            void *pages[BATCH];
            unsigned n = 0;
            for (; n < BATCH; ++n) {
                u64 start = mem_bench_tick();
                void *page = page_alloc();
                u64 end = mem_bench_tick();
                if (!page) { valid = false; break; }
                pages[n] = page;
                mem_latency_add(&alloc, end - start);
            }
            while (n) {
                void *page = pages[--n];
                u64 start = mem_bench_tick();
                page_free(page);
                u64 end = mem_bench_tick();
                mem_latency_add(&release, end - start);
            }
        }
        if (page_free_count() != free_before) valid = false;
        printk("[membench-watermark] pressure=%u held=%lu free=%lu\n", pressure, occupied, free_before);
        emit_latency(pressure, "alloc", &alloc);
        emit_latency(pressure, "free", &release);
    }
    while (held) {
        struct held_page *next = held->next;
        page_free(held);
        held = next;
    }
    usize after = page_free_count();
    printk("[membench] %s mode=allocator baseline=%lu after=%lu\n",
           valid && baseline == after ? "PASS" : "FAIL", baseline, after);
}
