/* EastOS: repeatable process lifecycle, capacity and scheduling workloads. */
typedef unsigned long word;

enum { SYS_EXIT = 2, SYS_YIELD = 3, SYS_SPAWN = 8, SYS_WAIT = 9, SYS_MARK = 20 };
enum { PASS = 37, ENOMEM = 12, CHILD_LIMIT = 7, WAVES = 8, YIELDS = 128 };
#ifndef SCHED_SPIN_STEPS
#define SCHED_SPIN_STEPS 40000000UL
#endif

static inline long call(word number, word arg)
{
    register word a0 asm("a0") = arg;
    register word a7 asm("a7") = number;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (long)a0;
}

static __attribute__((noreturn)) void finish(word status)
{
    (void)call(SYS_EXIT, status);
    __builtin_unreachable();
}

#if SCHED_LOAD <= 3
static void mark(word phase)
{
    if (call(SYS_MARK, phase) != 0) finish(100);
}

static void spawn_batch(const char *image, long pids[CHILD_LIMIT], unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        pids[i] = call(SYS_SPAWN, (word)image);
        if (pids[i] <= 0 || (i && pids[i] <= pids[i - 1])) finish(101);
    }
}

static void reap_batch(const long pids[CHILD_LIMIT], unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (call(SYS_WAIT, (word)pids[i]) != PASS) finish(102);
}
#endif

void _start(void)
{
#if SCHED_LOAD == 0
    long pids[CHILD_LIMIT];
    for (unsigned population = 0; population < 3; ++population) {
        unsigned count = population == 0 ? 1U : population == 1 ? 3U : CHILD_LIMIT;
        mark(101 + population);
        for (unsigned wave = 0; wave < WAVES; ++wave) {
            spawn_batch("sctiny.elf", pids, count);
            reap_batch(pids, count);
        }
    }
    mark(104);
#elif SCHED_LOAD == 1
    long pids[CHILD_LIMIT];
    mark(111);
    spawn_batch("sccpu.elf", pids, CHILD_LIMIT);
    /* Even a child that has exited still owns its zombie slot until wait. */
    for (unsigned attempt = 0; attempt < 4; ++attempt)
        if (call(SYS_SPAWN, (word)"sctiny.elf") != -ENOMEM) finish(103);
    mark(112);
    reap_batch(pids, CHILD_LIMIT);
    mark(113);
    for (unsigned i = 0; i < 2; ++i) {
        spawn_batch("sctiny.elf", pids, 1);
        if (call(SYS_YIELD, 0) != 0) finish(104);
        reap_batch(pids, 1);
    }
    mark(114);
#elif SCHED_LOAD == 2
    long pids[CHILD_LIMIT];
    for (unsigned epoch = 0; epoch < WAVES; ++epoch) {
        mark(131 + epoch);
        spawn_batch("sccpu.elf", pids, CHILD_LIMIT);
        reap_batch(pids, CHILD_LIMIT);
    }
    mark(139);
#elif SCHED_LOAD == 3
    long pids[CHILD_LIMIT];
    mark(121);
    spawn_batch("scywork.elf", pids, CHILD_LIMIT);
    reap_batch(pids, CHILD_LIMIT);
    mark(122);
#elif SCHED_LOAD == 4
    /* Minimal lifecycle child: loading work is the project ELF reader. */
#elif SCHED_LOAD == 5
    /* Fixed iterations: descheduled time cannot finish a worker's work. */
    word left = SCHED_SPIN_STEPS;
    asm volatile("1: addi %0, %0, -1; bnez %0, 1b" : "+r"(left) :: "memory");
#elif SCHED_LOAD == 6
    for (unsigned i = 0; i < YIELDS; ++i)
        if (call(SYS_YIELD, 0) != 0) finish(104);
#else
#error Invalid SCHED_LOAD
#endif
    finish(PASS);
}
