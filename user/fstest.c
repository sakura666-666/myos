/* 文件系统验收：64 KiB 多块写、seek 读回、unlink、再创建。 */
typedef unsigned long word;

enum { BLOCK = 4096, BLOCKS = 16, LIMIT = BLOCK * BLOCKS };
static volatile unsigned char buf[BLOCK] __attribute__((aligned(BLOCK)));

static long call1(word n, word a) {
    register word a0 asm("a0") = a;
    register word a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (long)a0;
}

static long call2(word n, word a, word b) {
    register word a0 asm("a0") = a;
    register word a1 asm("a1") = b;
    register word a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a7) : "memory");
    return (long)a0;
}

static long call3(word n, word a, word b, word c) {
    register word a0 asm("a0") = a;
    register word a1 asm("a1") = b;
    register word a2 asm("a2") = c;
    register word a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return (long)a0;
}

static unsigned char pattern(unsigned block, unsigned offset) {
    return (unsigned char)(17U * block + 13U * offset + (offset >> 8));
}

static __attribute__((noreturn)) void finish(word status) {
    call1(2, status);
    __builtin_unreachable();
}

void _start(void) {
    const word name = (word)"/big", data = (word)buf;
    if (call1(13, name) != -2) finish(41);
    long fd = call1(4, name);
    if (fd < 3) finish(42);
    for (unsigned b = 0; b < BLOCKS; ++b) {
        for (unsigned i = 0; i < BLOCK; ++i) buf[i] = pattern(b, i);
        if (call3(1, (word)fd, data, BLOCK) != BLOCK) finish(43);
    }
    if (call3(1, (word)fd, data, 1) != -28 || call1(6, (word)fd) != 0)
        finish(44);

    fd = call1(13, name);
    if (fd < 3) finish(45);
    for (unsigned visit = 0; visit < BLOCKS; ++visit) {
        unsigned b = (5 * visit) % BLOCKS;
        if (call2(15, (word)fd, b * BLOCK) != b * BLOCK ||
            call3(5, (word)fd, data, BLOCK) != BLOCK) finish(46);
        for (unsigned i = 0; i < BLOCK; ++i)
            if (buf[i] != pattern(b, i)) finish(47);
    }
    if (call2(15, (word)fd, LIMIT) != LIMIT ||
        call3(5, (word)fd, data, 1) != 0 ||
        call2(15, (word)fd, LIMIT + 1) != -22 ||
        call1(6, (word)fd) != 0) finish(48);

    if (call1(14, name) != 0 || call1(13, name) != -2) finish(49);
    fd = call1(4, name);
    if (fd < 3 || call3(5, (word)fd, data, 1) != 0 ||
        call1(6, (word)fd) != 0 || call1(14, name) != 0) finish(50);

    fd = call1(4, (word)"/keep");
    if (fd < 3 || call3(1, (word)fd, (word)"ok", 2) != 2 ||
        call1(6, (word)fd) != 0) finish(51);
    static const char msg[] = "[fs-limit] PASS bytes=65536 blocks=16\n";
    if (call3(1, 1, (word)msg, sizeof(msg) - 1) != sizeof(msg) - 1) finish(52);
    finish(37);
}
