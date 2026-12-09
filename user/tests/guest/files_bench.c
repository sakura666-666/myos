/* EastOS: file-system benchmark workloads; 10 MHz U-mode clock in QEMU virt. */
typedef unsigned long word;
typedef unsigned char byte;

enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5,
       SYS_CLOSE = 6, SYS_OPEN_EXISTING = 13, ENOENT = 2, ENOSPC = 28 };
enum { FILE_BYTES = 1024, SMALL_BYTES = 64, BINS = 33 };
struct latency { word n, bytes, min, max, sum; unsigned bins[BINS]; };
#if FILEBENCH_CASE == 2
static struct latency measured[8][4];
static struct latency combined[4];
static word wall_ticks[8];
#else
static struct latency measured[1];
#endif
#if FILEBENCH_CASE != 1
static byte payload[FILE_BYTES] __attribute__((aligned(4096)));
#endif

static inline long call(word number, word arg0, word arg1, word arg2)
{
    register word a0 asm("a0") = arg0;
    register word a1 asm("a1") = arg1;
    register word a2 asm("a2") = arg2;
    register word a7 asm("a7") = number;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return (long)a0;
}

static inline word tick(void)
{
    word value;
    asm volatile("rdtime %0" : "=r"(value) :: "memory");
    return value;
}

static __attribute__((noreturn)) void done(word status)
{
    (void)call(SYS_EXIT, status, 0, 0);
    __builtin_unreachable();
}

static char *put(char *out, const char *s)
{
    while (*s) *out++ = *s++;
    return out;
}

static char *number(char *out, word value)
{
    char reverse[20];
    unsigned n = 0;
    do { reverse[n++] = '0' + value % 10; value /= 10; } while (value);
    while (n) *out++ = reverse[--n];
    return out;
}

static void line(const char *start, const char *end)
{
    (void)call(SYS_WRITE, 1, (word)start, (word)(end - start));
}

static __attribute__((noreturn)) void fail(const char *where, long actual)
{
    char buf[120];
    char *out = put(put(put(buf, "[fsbench] FAIL stage="), where), " actual=");
    word magnitude = (word)actual;
    if (actual < 0) { *out++ = '-'; magnitude = 0 - magnitude; }
    out = number(out, magnitude);
    *out++ = '\n';
    line(buf, out);
    done(1);
}

static void reset(struct latency *s)
{
    s->n = s->bytes = s->min = s->max = s->sum = 0;
    for (unsigned i = 0; i < BINS; ++i) s->bins[i] = 0;
}

static void sample(struct latency *s, word delta, unsigned bytes)
{
    unsigned bin = delta != 0;
    for (word v = delta; v > 1 && bin < BINS - 1; v >>= 1) ++bin;
    ++s->bins[bin];
    if (!s->n || delta < s->min) s->min = delta;
    if (!s->n || delta > s->max) s->max = delta;
    ++s->n; s->bytes += bytes; s->sum += delta;
}

static void percentile(const struct latency *s, unsigned tail_divisor, word *low, word *high)
{
    word rank = s->n - s->n / tail_divisor;
    if (rank == s->n) { *low = *high = s->max; return; }
    word cumulative = 0;
    for (unsigned b = 0; b < BINS; ++b) {
        cumulative += s->bins[b];
        if (cumulative < rank) continue;
        word lo = b ? 1UL << (b - 1) : 0;
        word hi = b == BINS - 1 ? s->max : (1UL << b) - 1;
        *low = lo < s->min ? s->min : lo;
        *high = hi > s->max ? s->max : hi;
        return;
    }
    fail("percentile", rank);
}

static char *field(char *out, const char *key, word value)
{
    return number(put(out, key), value);
}

static void report(const char *phase, const char *op, const struct latency *s)
{
    word p99_lo, p99_hi, p999_lo, p999_hi;
    percentile(s, 100, &p99_lo, &p99_hi);
    percentile(s, 1000, &p999_lo, &p999_hi);
    char buf[320];
    char *out = put(put(put(put(buf, "[fsbench-op] phase="), phase), " op="), op);
    out = field(out, " n=", s->n);
    out = field(out, " bytes=", s->bytes);
    out = field(out, " ticks=", s->sum);
    out = field(out, " min=", s->min);
    out = field(out, " max=", s->max);
    out = field(out, " sum=", s->sum);
    out = field(out, " p99_lo=", p99_lo);
    out = field(out, " p99_hi=", p99_hi);
    out = field(out, " p999_lo=", p999_lo);
    out = field(out, " p999_hi=", p999_hi);
    *out++ = '\n';
    line(buf, out);
}

static void path(char name[5], unsigned id)
{
    name[0] = '/'; name[1] = 'b'; name[2] = '0' + id / 10;
    name[3] = '0' + id % 10; name[4] = 0;
}

static long open_file(unsigned cmd, unsigned id, struct latency *s)
{
    char name[5];
    path(name, id);
    word before = s ? tick() : 0;
    long fd = call(cmd, (word)name, 0, 0);
    if (s) sample(s, tick() - before, 0);
    return fd;
}

static void close_file(long fd)
{
    long rc = call(SYS_CLOSE, (word)fd, 0, 0);
    if (rc != 0) fail("close", rc);
}

static unsigned next_file(unsigned *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state >> 16;
}

#if FILEBENCH_CASE != 1
static byte pattern(unsigned id, unsigned generation, unsigned offset)
{
    return (byte)(37 * id + 53 * generation + 17 * offset + offset / 7);
}

static void transfer(unsigned id, unsigned bytes, unsigned generation, int writing,
                     struct latency *s)
{
    long fd = open_file(SYS_OPEN_EXISTING, id, 0);
    if (fd < 0) fail("open-data-file", fd);
    if (writing)
        for (unsigned i = 0; i < bytes; ++i) payload[i] = pattern(id, generation, i);
    else
        for (unsigned i = 0; i < bytes; ++i) payload[i] = (byte)~pattern(id, generation, i);
    word before = s ? tick() : 0;
    long rc = call(writing ? SYS_WRITE : SYS_READ, (word)fd, (word)payload, bytes);
    if (s) sample(s, tick() - before, bytes);
    if (rc != (long)bytes) fail(writing ? "write-length" : "read-length", rc);
    if (!writing)
        for (unsigned i = 0; i < bytes; ++i)
            if (payload[i] != pattern(id, generation, i)) fail("read-content-offset", i);
    close_file(fd);
}

static void setup(unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        long missing = open_file(SYS_OPEN_EXISTING, i, 0);
        if (missing != -ENOENT) fail("initially-missing", missing);
        long fd = open_file(SYS_OPEN, i, 0);
        if (fd < 0) fail("setup-create", fd);
        close_file(fd);
        unsigned bytes = FILE_BYTES;
#if FILEBENCH_CASE == 2
        if (i < 4) bytes = SMALL_BYTES;
#endif
        transfer(i, bytes, 1, 1, 0);
    }
}
#endif

#if FILEBENCH_CASE == 0
static void run_data(void)
{
    struct latency *s = &measured[0];
    setup(8);
    /* 单文件容量不再是 1 KiB：写 64 KiB 再逐字节读回校验。 */
    {
        long fd = open_file(SYS_OPEN, 90, 0);
        if (fd < 0) fail("capacity-create", fd);
        for (unsigned block = 0; block < 64; ++block) {
            for (unsigned i = 0; i < FILE_BYTES; ++i) payload[i] = pattern(90, block, i);
            long rc = call(SYS_WRITE, (word)fd, (word)payload, FILE_BYTES);
            if (rc != (long)FILE_BYTES) fail("capacity-write", rc);
        }
        close_file(fd);
        fd = open_file(SYS_OPEN_EXISTING, 90, 0);
        if (fd < 0) fail("capacity-reopen", fd);
        for (unsigned block = 0; block < 64; ++block) {
            long rc = call(SYS_READ, (word)fd, (word)payload, FILE_BYTES);
            if (rc != (long)FILE_BYTES) fail("capacity-read", rc);
            for (unsigned i = 0; i < FILE_BYTES; ++i)
                if (payload[i] != pattern(90, block, i))
                    fail("capacity-content", block * FILE_BYTES + i);
        }
        close_file(fd);
    }
    reset(s);
    for (unsigned i = 0; i < 1024; ++i) transfer(i % 8, FILE_BYTES, 2, 1, s);
    report("seq", "write", s);
    reset(s);
    for (unsigned i = 0; i < 1024; ++i) transfer(i % 8, FILE_BYTES, 2, 0, s);
    report("seq", "read", s);
    reset(s);
    unsigned random = 0xf5353a23U;
    for (unsigned i = 0; i < 1024; ++i) transfer(next_file(&random) % 8, SMALL_BYTES, 2, 0, s);
    report("small", "read", s);
    reset(s);
    random = 0xf5353a23U;
    unsigned seen = 0;
    for (unsigned i = 0; i < 1024; ++i) {
        unsigned id = next_file(&random) % 8;
        seen |= 1U << id;
        transfer(id, SMALL_BYTES, 3, 1, s);
    }
    if (seen != 255) fail("small-file-coverage", seen);
    for (unsigned i = 0; i < 8; ++i) transfer(i, SMALL_BYTES, 3, 0, 0);
    report("small", "write", s);
}
#elif FILEBENCH_CASE == 1
static void run_data(void)
{
    struct latency *s = &measured[0];
    /* Reserve one fixture slot outside the timed 15-file benchmark. */
    long worker = call(SYS_OPEN, (word)"/meta-fixture", 0, 0);
    if (worker < 0) fail("meta-fixture", worker);
    close_file(worker);
    reset(s);
    for (unsigned i = 0; i < 15; ++i) {
        long missing = open_file(SYS_OPEN_EXISTING, i, 0);
        if (missing != -ENOENT) fail("initially-missing", missing);
        long fd = open_file(SYS_OPEN, i, s);
        if (fd < 0) fail("meta-create", fd);
        close_file(fd);
    }
    /* 目录不再是 16 个固定槽：继续创建更多文件，确认按容量按需增长。 */
    for (unsigned id = 48; id < 64; ++id) {
        long fd = open_file(SYS_OPEN, id, 0);
        if (fd < 0) fail("directory-growth", fd);
        close_file(fd);
    }
    long reopen = open_file(SYS_OPEN_EXISTING, 63, 0);
    if (reopen < 0) fail("directory-reopen", reopen);
    close_file(reopen);
    report("meta", "create", s);
    reset(s);
    unsigned random = 0x8ecaac31U;
    for (unsigned i = 0; i < 2048; ++i) {
        long fd = open_file(SYS_OPEN_EXISTING, next_file(&random) % 15, s);
        if (fd < 0) fail("meta-open-existing", fd);
        close_file(fd);
    }
    report("meta", "open", s);
    reset(s);
    for (unsigned i = 0; i < 2048; ++i) {
        long rc = open_file(SYS_OPEN_EXISTING, 16 + next_file(&random) % 16, s);
        if (rc != -ENOENT) fail("meta-intentional-miss", rc);
    }
    report("meta", "miss", s);
}
#elif FILEBENCH_CASE == 2
static void report_phase(const char *phase, word ticks)
{
    char buf[96];
    char *out = put(put(buf, "[fsbench-phase] phase="), phase);
    out = field(out, " ticks=", ticks);
    *out++ = '\n';
    line(buf, out);
}

static void accumulate(struct latency *to, const struct latency *from)
{
    if (!to->n || from->min < to->min) to->min = from->min;
    if (from->max > to->max) to->max = from->max;
    to->n += from->n;
    to->bytes += from->bytes;
    to->sum += from->sum;
    for (unsigned b = 0; b < BINS; ++b) to->bins[b] += from->bins[b];
}

static void report_mix(const char *phase, const struct latency *stats, word ticks)
{
    report_phase(phase, ticks);
    report(phase, "read64", &stats[0]);
    report(phase, "read1024", &stats[1]);
    report(phase, "write64", &stats[2]);
    report(phase, "write1024", &stats[3]);
}

static void run_data(void)
{
    unsigned versions[8];
    for (unsigned i = 0; i < 8; ++i) versions[i] = 1;
    unsigned random = 0x17cf5a39U;
    char phase[] = "mix00";
    setup(8);
    for (unsigned w = 0; w < 8; ++w)
        for (unsigned j = 0; j < 4; ++j) reset(&measured[w][j]);
    for (unsigned w = 0; w < 8; ++w) {
        word start = tick();
        for (unsigned i = 0; i < 1024; ++i) {
            unsigned large = (i >> 2) & 1U;
            unsigned write = (i & 3U) == 0;
            unsigned id = 4 * large + next_file(&random) % 4;
            if (write) ++versions[id];
            transfer(id, large ? FILE_BYTES : SMALL_BYTES, versions[id], write,
                     &measured[w][2 * write + large]);
        }
        wall_ticks[w] = tick() - start;
        for (unsigned i = 0; i < 8; ++i)
            transfer(i, i < 4 ? SMALL_BYTES : FILE_BYTES, versions[i], 0, 0);
    }
    for (unsigned j = 0; j < 4; ++j) reset(&combined[j]);
    word total = 0;
    for (unsigned w = 0; w < 8; ++w) {
        phase[4] = '1' + w;
        report_mix(phase, measured[w], wall_ticks[w]);
        total += wall_ticks[w];
        for (unsigned j = 0; j < 4; ++j) accumulate(&combined[j], &measured[w][j]);
    }
    report_mix("mixall", combined, total);
}
#else
#error Unsupported FILEBENCH_CASE
#endif

void _start(void)
{
    run_data();
    static const char marker[] = "[fsbench] result=37\n";
    line(marker, marker + sizeof(marker) - 1);
    done(37);
}
