/* Portable workload: same ABI, source, test size, and observations on all three kernels. */
typedef unsigned long word;
typedef unsigned char byte;

enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5,
       SYS_CLOSE = 6, SYS_OPEN_EXISTING = 13 };

static long call(word number, word a, word b, word c)
{
    register word a0 asm("a0") = a, a1 asm("a1") = b, a2 asm("a2") = c;
    register word a7 asm("a7") = number;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return (long)a0;
}

static word tick(void)
{
    word value;
    asm volatile("rdtime %0" : "=r"(value) :: "memory");
    return value;
}

static __attribute__((noreturn)) void finish(word status)
{
    call(SYS_EXIT, status, 0, 0);
    __builtin_unreachable();
}

static char *put(char *out, const char *s)
{
    while (*s) *out++ = *s++;
    return out;
}

static char *num(char *out, word x)
{
    char digits[20];
    unsigned n = 0;
    do { digits[n++] = '0' + x % 10; x /= 10; } while (x);
    while (n) *out++ = digits[--n];
    return out;
}

static void report(const char *name, word n, word bytes, word ticks)
{
    char buf[128];
    char *out = put(put(buf, "[compare] case="), name);
    out = num(put(out, " n="), n);
    out = num(put(out, " bytes="), bytes);
    out = num(put(out, " ticks="), ticks);
    *out++ = '\n';
    if (call(SYS_WRITE, 1, (word)buf, (word)(out - buf)) != out - buf) finish(6);
}

#if COMPARE_CASE == 0 || COMPARE_CASE == 1 || COMPARE_CASE == 3
enum { PAGES = COMPARE_CASE == 3 ? 2 : 12, WORDS = 512, ROUNDS = COMPARE_CASE == 3 ? 4096 : 64 };
static volatile word data[PAGES][WORDS] __attribute__((aligned(4096)));

static void pair(const unsigned *order, unsigned epoch)
{
    for (unsigned i = 0; i < PAGES; ++i) {
        unsigned page = order[i];
        data[page][0] = (word)epoch * 257 + page;
    }
    for (unsigned i = 0; i < PAGES; ++i) {
        unsigned page = order[i];
        if (data[page][0] != (word)epoch * 257 + page) finish(1);
    }
}

void _start(void)
{
    unsigned order[PAGES];
    for (unsigned i = 0; i < PAGES; ++i) order[i] = i;
#if COMPARE_CASE == 1
    unsigned seed = 0x243f6a88U;
    for (unsigned i = PAGES - 1; i > 0; --i) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        unsigned j = seed % (i + 1), tmp = order[j];
        order[j] = order[i]; order[i] = tmp;
    }
#endif
    pair(order, 1);
    word before = tick();
    for (unsigned epoch = 2; epoch < 2 + ROUNDS; ++epoch) pair(order, epoch);
    word elapsed = tick() - before;
    report(COMPARE_CASE == 3 ? "mem_hot" : COMPARE_CASE == 0 ? "mem_seq" : "mem_rand", 2 * ROUNDS * PAGES,
           2 * ROUNDS * PAGES * sizeof(word), elapsed);
    finish(37);
}
#elif COMPARE_CASE == 2
enum { FILES = 4, LENGTH = 1024, REQUESTS = 512 };
static byte data[LENGTH] __attribute__((aligned(4096)));

static long open_file(unsigned id, int create)
{
    char path[4] = {'/', 'c', (char)('0' + id), 0};
    long fd = call(create ? SYS_OPEN : SYS_OPEN_EXISTING, (word)path, 0, 0);
    if (fd < 0) finish(2);
    return fd;
}

static void close_file(long fd)
{
    if (call(SYS_CLOSE, (word)fd, 0, 0) != 0) finish(3);
}

static byte pattern(unsigned i, unsigned generation, unsigned id)
{
    return (byte)(13 * i + i / 7 + 29 * generation + 71 * id);
}

void _start(void)
{
    unsigned version[FILES];
    for (unsigned id = 0; id < FILES; ++id) {
        long fd = open_file(id, 1);
        for (unsigned i = 0; i < LENGTH; ++i) data[i] = pattern(i, 0, id);
        if (call(SYS_WRITE, (word)fd, (word)data, LENGTH) != LENGTH) finish(4);
        close_file(fd);
        version[id] = 0;
    }
    word write_ticks = 0, read_ticks = 0;
    for (unsigned request = 0; request < REQUESTS; ++request) {
        unsigned id = request % FILES, generation = ++version[id];
        long fd = open_file(id, 0);
        for (unsigned i = 0; i < LENGTH; ++i) data[i] = pattern(i, generation, id);
        word before = tick();
        long written = call(SYS_WRITE, (word)fd, (word)data, LENGTH);
        write_ticks += tick() - before;
        if (written != LENGTH) finish(4);
        close_file(fd);
    }
    for (unsigned request = 0; request < REQUESTS; ++request) {
        unsigned id = request % FILES, generation = version[id];
        long fd = open_file(id, 0);
        for (unsigned i = 0; i < LENGTH; ++i) data[i] = (byte)~pattern(i, generation, id);
        word before = tick();
        long read = call(SYS_READ, (word)fd, (word)data, LENGTH);
        read_ticks += tick() - before;
        if (read != LENGTH) finish(5);
        for (unsigned i = 0; i < LENGTH; ++i)
            if (data[i] != pattern(i, generation, id)) finish(5);
        close_file(fd);
    }
    report("fs_write", REQUESTS, REQUESTS * LENGTH, write_ticks);
    report("fs_read", REQUESTS, REQUESTS * LENGTH, read_ticks);
    finish(37);
}
#else
#error Unsupported COMPARE_CASE
#endif
