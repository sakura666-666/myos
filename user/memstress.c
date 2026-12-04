/* 顺序访问 16 个数据页（约 64 KiB），用 3 页预算强制 Clock 反复换入换出。
 * .data 里保留一个初值，确保 PT_LOAD 段有文件内容、加载器能接受它的偏移。 */
typedef unsigned long word;

static volatile word seed = 1;
static volatile word area[8190]; /* 65520 B，覆盖到第 16 页 */

static long call(word number, word arg) {
    register word a0 asm("a0") = arg;
    register word a7 asm("a7") = number;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (long)a0;
}

void _start(void) {
    int ok = seed == 1;
    for (unsigned page = 0; page < 16; ++page) area[page * 512] = seed + (word)page;
    for (unsigned pass = 0; pass < 3; ++pass)
        for (unsigned page = 0; page < 16; ++page)
            ok &= area[page * 512] == seed + (word)page;
    call(2, ok ? 37 : 1);
    __builtin_unreachable();
}
