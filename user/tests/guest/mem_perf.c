/* EastOS 内存策略负载；经由 memobserve 读取阶段计数。 */
typedef unsigned long word;
#define STRIDE 512U
#define HOT 8U
static long call(word number, word arg)
{
    register word a0 asm("a0") = arg;
    register word a7 asm("a7") = number;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (long)a0;
}
static void mark(word tag) { (void)call(18, tag); }
#if MEM_PERF_CASE == 0
#define DATA_PAGES 136U
#elif MEM_PERF_CASE == 1 || MEM_PERF_CASE == 2 || MEM_PERF_CASE == 5 || MEM_PERF_CASE == 6 || MEM_PERF_CASE == 7
#define DATA_PAGES 128U
#elif MEM_PERF_CASE == 3 || MEM_PERF_CASE == 4
#define DATA_PAGES HOT
#else
#error Invalid MEM_PERF_CASE
#endif
/* Keep this at the start of the writable load segment; group starts at page 16. */
static volatile word data[DATA_PAGES * STRIDE] __attribute__((aligned(4096)));
#define CELL(page) data[(page) * STRIDE]
void _start(void)
{
    int ok = 1;
#if MEM_PERF_CASE == 0
    for (unsigned i = 0; i < HOT; ++i)
        CELL(i) = i + 1;
    mark(100);
    for (unsigned i = 0; i < HOT; ++i)
        ok &= CELL(i) == i + 1;
    mark(101);
    for (unsigned i = HOT; i < DATA_PAGES; ++i)
        ok &= CELL(i) == 0;
    mark(102);
    for (unsigned i = 0; i < HOT; ++i)
        ok &= CELL(i) == i + 1;
    mark(103);
#elif MEM_PERF_CASE == 1 || MEM_PERF_CASE == 2
    /* Identical sequential prefix. At page 16 a cold group can fit in 32 slots. */
    mark(200);
    for (unsigned i = 0; i <= 16; ++i)
        ok &= CELL(i) == 0;
    for (unsigned i = 0; i < 15; ++i)
        ok &= CELL((MEM_PERF_CASE == 1 ? 17 : 32) + i) == 0;
    mark(201);
    /* Outside timed workload: induce eviction to count unused neighbors. */
    for (unsigned i = 64; i < DATA_PAGES; ++i)
        ok &= CELL(i) == 0;
    mark(202);
#elif MEM_PERF_CASE == 3 || MEM_PERF_CASE == 4
    for (unsigned i = 0; i < HOT; ++i)
        CELL(i) = i + 1;
#if MEM_PERF_CASE == 4
    long child = call(8, (word)"membscan.elf");
    ok &= child > 0;
#endif
    mark(300);
    for (unsigned round = 0; round < 64; ++round) {
        for (unsigned i = 0; i < HOT; ++i)
            ok &= CELL(i) == i + 1;
        (void)call(10, 1);
    }
    mark(301);
#if MEM_PERF_CASE == 4
    if (child > 0)
        ok &= call(9, (word)child) == 37;
#endif
#elif MEM_PERF_CASE == 6
    mark(500);
    for (unsigned i = 0; i <= 20; ++i)
        ok &= CELL(i) == 0;
    mark(501);
    /* Abandon the remainder of the prefetched region and turn over the slots. */
    for (unsigned i = 64; i < 112; ++i)
        ok &= CELL(i) == 0;
    mark(502);
    /* Revisit eight warm pages in reverse order at each pass. */
    for (unsigned pass = 0; pass < 16; ++pass)
        for (unsigned i = 0; i < HOT; ++i)
            ok &= CELL(111 - i) == 0;
    mark(503);
#elif MEM_PERF_CASE == 7
    /* Fill all 32 resident slots before entering steady-state measurement. */
    for (unsigned i = 0; i < 32; ++i)
        ok &= CELL(i) == 0;
    mark(600);
    /* Steady-state sequential scan across 96 pages (6 aligned 64 KiB blocks). */
    for (unsigned i = 32; i < 128; ++i)
        ok &= CELL(i) == 0;
    mark(601);
    /* Re-warm 8 hot pages (120..127) with PTE_A set before interleaved scan. */
    for (unsigned pass = 0; pass < 2; ++pass)
        for (unsigned i = 120; i < 128; ++i)
            ok &= CELL(i) == 0;
    mark(602);
    for (unsigned r = 0; r < 2; ++r) {
        for (unsigned i = 32 + r * 32; i < 64 + r * 32; ++i)
            ok &= CELL(i) == 0;
        for (unsigned i = 120; i < 128; ++i)
            ok &= CELL(i) == 0;
    }
    mark(603);
#else
    mark(400);
    for (unsigned pass = 0; pass < 4; ++pass) {
        for (unsigned i = 0; i < DATA_PAGES; ++i) {
            ok &= CELL(i) == 0;
            if ((i & 7U) == 7U)
                (void)call(10, 1);
        }
        if (pass == 1)
            mark(401);
    }
    mark(402);
#endif
    call(2, ok ? 37 : 1);
    __builtin_unreachable();
}
