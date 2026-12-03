typedef unsigned long word;

static long call(word number,word arg) {
    register word a0 asm("a0")=arg;
    register word a7 asm("a7")=number;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return a0;
}

#ifdef MEMORY_SEQUENTIAL
/* 顺序写一轮、顺序读两轮。768 KiB 工作集明显大于 128 KiB 驻留预算。 */
#define SEQUENTIAL_PAGES 192U
#define WORDS_PER_PAGE 512U
static volatile word stream[SEQUENTIAL_PAGES * WORDS_PER_PAGE]
    __attribute__((aligned(4096)));

void _start(void) {
    for (unsigned page = 0; page < SEQUENTIAL_PAGES; ++page)
        stream[page * WORDS_PER_PAGE] = (word)page + 1;

    int ok = 1;
    for (unsigned pass = 0; pass < 2; ++pass)
        for (unsigned page = 0; page < SEQUENTIAL_PAGES; ++page)
            ok &= stream[page * WORDS_PER_PAGE] == (word)page + 1;

    call(2, ok ? 37 : 1);
    __builtin_unreachable();
}
#else
static volatile word initial=37;
#define TEST_PAGES 64U
#define WORDS_PER_PAGE 512U
static volatile word values[TEST_PAGES * WORDS_PER_PAGE];

static unsigned page_word(unsigned visit, long pid) {
    /* 两个进程顺序访问，另一个走遍全部页面且保持非相邻访问。 */
    unsigned page = pid == 3 ? (visit * 17U) % TEST_PAGES : visit;
    return page * WORDS_PER_PAGE;
}
void _start(void) {
    long pid=call(7,0);
    int ok=initial==37;
    long first=0, second=0;
    if (pid==1) {
        first=call(8,(word)"memory.elf");
        second=call(8,(word)"memory.elf");
        ok &= first>0 && second>first;
    }
    initial=pid;
    for (unsigned visit = 0; visit < TEST_PAGES; ++visit) {
        unsigned i = page_word(visit, pid);
        ok &= values[i]==0;
        values[i]=pid+i;
    }
    call(10,10);
    for (unsigned visit = 0; visit < TEST_PAGES; ++visit) {
        unsigned i = page_word(visit, pid);
        ok &= values[i] == (word)pid + i;
    }
    ok &= initial==(word)pid;
    if (pid==1) { ok &= call(9,first)==37; ok &= call(9,second)==37; }
    call(2,ok ? 37 : 1);
    __builtin_unreachable();
}
#endif
