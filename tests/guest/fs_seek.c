/* 文件 ABI 自测（二）：seek 越界空洞、旧块残留、删除中的句柄、失效 fd。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_UNLINK = 24, SYS_SEEK = 25, SYS_OPEN_TRUNC = 27 };
enum { ENOENT = 2, EBADF = 9 };
enum { SET = 0 };

static u8 buf[16384] __attribute__((aligned(4096)));

static long call(u64 number, u64 a, u64 b, u64 c)
{
    register u64 a0 asm("a0") = a, a1 asm("a1") = b, a2 asm("a2") = c, a7 asm("a7") = number;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return (long)a0;
}

static void say(const char *s)
{
    unsigned n = 0;
    while (s[n]) ++n;
    call(SYS_WRITE, 1, (u64)s, n);
}

static void number(long value)
{
    char out[24];
    unsigned n = 0;
    unsigned long magnitude = (unsigned long)value;
    if (value < 0) { out[n++] = '-'; magnitude = 0 - magnitude; }
    char rev[24];
    unsigned k = 0;
    do { rev[k++] = (char)('0' + magnitude % 10); magnitude /= 10; } while (magnitude);
    while (k) out[n++] = rev[--k];
    call(SYS_WRITE, 1, (u64)out, n);
}

static void fail(const char *tag, long actual)
{
    say("[fsseek] FAIL ");
    say(tag);
    say(" actual=");
    number(actual);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

static void want(const char *tag, long actual, long expected)
{
    if (actual != expected) fail(tag, actual);
}

/* Failed loads must not consume any of the seven child slots. */
static void check_children(void)
{
    enum { SPAWN = 8, WAIT = 9 };
    long children[7];
    for (unsigned i = 0; i < 10; ++i)
        want("missing-child", call(SPAWN, (u64)"absent.elf", 0, 0), -ENOENT);
    for (unsigned i = 0; i < 7; ++i) {
        children[i] = call(SPAWN, (u64)"diskhello.elf", 0, 0);
        if (children[i] <= 0) fail("spawn", children[i]);
    }
    for (unsigned i = 0; i < 7; ++i) {
        want("child-status", call(WAIT, children[i], 0, 0), 7);
        want("already-reaped", call(WAIT, children[i], 0, 0), -22);
    }
}

void _start(void)
{
    check_children();
    const char *limit = "/1234567890123456789012345678901";
    long fd = call(SYS_OPEN_TRUNC, (u64)limit, 0, 0);
    want("max-name", fd, 3);
    want("seed", call(SYS_WRITE, fd, (u64)"K", 1), 1);
    want("long-name", call(SYS_OPEN_TRUNC,
         (u64)"/12345678901234567890123456789012", 0, 0), -22);
    want("rewind", call(SYS_SEEK, fd, 0, SET), 0);
    want("readonly", call(SYS_READ, fd, (u64)"K", 1), -22);
    want("unmapped", call(SYS_WRITE, fd, 0, 1), -22);
    want("offset", call(SYS_SEEK, fd, 0, 1), 0);
    want("read-seed", call(SYS_READ, fd, (u64)buf, 1), 1);
    want("seed-intact", buf[0], 'K');
    want("bad-origin", call(SYS_SEEK, fd, 0, 1UL << 32), -22);
    want("overflow", call(SYS_SEEK, fd, 0x7fffffffffffffffUL, 1), -22);
    want("underflow", call(SYS_SEEK, fd, 1UL << 63, 2), -22);
    want("unchanged", call(SYS_SEEK, fd, 0, 1), 1);
    want("largest", call(SYS_SEEK, fd, 0xffffffffUL, SET), 0xffffffffL);
    want("past-max", call(SYS_SEEK, fd, 1, 1), -22);
    want("still-max", call(SYS_SEEK, fd, 0, 1), 0xffffffffL);
    want("close-limit", call(SYS_CLOSE, fd, 0, 0), 0);
    want("unlink-limit", call(SYS_UNLINK, (u64)limit, 0, 0), 0);
    /* 1) seek 越过文件尾再写：中间必须读回全 0 */
    long hole = call(SYS_OPEN_TRUNC, (u64)"/hole", 0, 0);
    want("hole-open", hole, 3);
    want("hole-seek", call(SYS_SEEK, (u64)hole, 8192, SET), 8192);
    want("hole-write", call(SYS_WRITE, (u64)hole, (u64)"HOLE", 4), 4);
    want("hole-rewind", call(SYS_SEEK, (u64)hole, 0, SET), 0);
    want("hole-read", call(SYS_READ, (u64)hole, (u64)buf, 8196), 8196);
    for (unsigned i = 0; i < 8192; ++i)
        if (buf[i] != 0) fail("hole-not-zero", i);
    if (buf[8192] != 'H' || buf[8193] != 'O' || buf[8194] != 'L' || buf[8195] != 'E')
        fail("hole-tail", buf[8192]);
    want("hole-close", call(SYS_CLOSE, (u64)hole, 0, 0), 0);

    /* 2) 空洞不能读出被删除文件的旧块内容 */
    long old = call(SYS_OPEN, (u64)"/old", 0, 0);
    want("old-open", old, 3);
    for (unsigned i = 0; i < 8192; ++i) buf[i] = 0xAA;
    want("old-write", call(SYS_WRITE, (u64)old, (u64)buf, 8192), 8192);
    want("old-close", call(SYS_CLOSE, (u64)old, 0, 0), 0);
    want("old-unlink", call(SYS_UNLINK, (u64)"/old", 0, 0), 0);
    long fresh = call(SYS_OPEN_TRUNC, (u64)"/new", 0, 0);
    want("new-open", fresh, 3);
    want("new-seek", call(SYS_SEEK, (u64)fresh, 4096, SET), 4096);
    want("new-write", call(SYS_WRITE, (u64)fresh, (u64)"NEW!", 4), 4);
    want("new-rewind", call(SYS_SEEK, (u64)fresh, 0, SET), 0);
    want("new-read", call(SYS_READ, (u64)fresh, (u64)buf, 4100), 4100);
    for (unsigned i = 0; i < 4096; ++i)
        if (buf[i] != 0) fail("stale-block-leak", i);
    if (buf[4096] != 'N' || buf[4097] != 'E' || buf[4098] != 'W' || buf[4099] != '!')
        fail("new-tail", buf[4096]);
    want("new-close", call(SYS_CLOSE, (u64)fresh, 0, 0), 0);

    /* 3) 删除仍在打开的文件：旧句柄读得完，关闭后才回收 */
    long live = call(SYS_OPEN_TRUNC, (u64)"/live", 0, 0);
    want("live-open", live, 3);
    for (unsigned i = 0; i < 4096; ++i) buf[i] = (u8)(i * 7 + 3);
    want("live-write", call(SYS_WRITE, (u64)live, (u64)buf, 4096), 4096);
    want("live-close", call(SYS_CLOSE, (u64)live, 0, 0), 0);
    long held = call(SYS_OPEN_EXISTING, (u64)"/live", 0, 0);
    want("live-reopen", held, 3);
    want("live-unlink", call(SYS_UNLINK, (u64)"/live", 0, 0), 0);
    want("live-gone", call(SYS_OPEN_EXISTING, (u64)"/live", 0, 0), -ENOENT);
    want("live-rewind", call(SYS_SEEK, (u64)held, 0, SET), 0);
    want("live-read", call(SYS_READ, (u64)held, (u64)buf, 4096), 4096);
    for (unsigned i = 0; i < 4096; ++i)
        if (buf[i] != (u8)(i * 7 + 3)) fail("live-content", i);
    want("live-close-held", call(SYS_CLOSE, (u64)held, 0, 0), 0);
    want("closed-read", call(SYS_READ, (u64)held, (u64)buf, 1), -EBADF);
    want("bad-close", call(SYS_CLOSE, 99, 0, 0), -EBADF);
    say("[fsseek] done\n");
    call(SYS_EXIT, 37, 0, 0);
    for (;;) {}
}
