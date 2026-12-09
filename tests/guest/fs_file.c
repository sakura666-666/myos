/* 文件 ABI 自测（一）：独占创建、截断、追加、双句柄偏移、seek 返回值与错误码。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_SEEK = 25, SYS_OPEN_APPEND = 26, SYS_OPEN_TRUNC = 27,
       SYS_OPEN_EXCL = 28 };
enum { ENOENT = 2, EBADF = 9, EEXIST = 17, EINVAL = 22 };
enum { SET = 0, CUR = 1, END = 2 };

static u8 buf[64] __attribute__((aligned(4096)));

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
    say("[fsfile] FAIL ");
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

static void expect_bytes(const char *tag, long fd, const char *expect, u64 len)
{
    long rc = call(SYS_READ, (u64)fd, (u64)buf, len);
    if (rc != (long)len) fail(tag, rc);
    for (u64 i = 0; i < len; ++i)
        if (buf[i] != (u8)expect[i]) fail(tag, (long)i);
}

void _start(void)
{
    /* 独占创建 */
    long fd = call(SYS_OPEN_EXCL, (u64)"/e", 0, 0);
    want("excl-create", fd, 3);
    want("excl-write", call(SYS_WRITE, (u64)fd, (u64)"abc", 3), 3);
    want("excl-close", call(SYS_CLOSE, (u64)fd, 0, 0), 0);
    want("excl-again", call(SYS_OPEN_EXCL, (u64)"/e", 0, 0), -EEXIST);
    want("excl-no-parent", call(SYS_OPEN_EXCL, (u64)"/nodir/e", 0, 0), -ENOENT);

    /* 截断 */
    long trunc = call(SYS_OPEN_TRUNC, (u64)"/e", 0, 0);
    want("trunc-open", trunc, 3);
    want("trunc-empty", call(SYS_READ, (u64)trunc, (u64)buf, 8), 0);
    want("trunc-write", call(SYS_WRITE, (u64)trunc, (u64)"abc", 3), 3);
    want("trunc-close", call(SYS_CLOSE, (u64)trunc, 0, 0), 0);

    /* 追加：写入落到文件尾，即使先 seek 到 0 */
    long app = call(SYS_OPEN_APPEND, (u64)"/e", 0, 0);
    want("append-open", app, 3);
    want("append-write", call(SYS_WRITE, (u64)app, (u64)"de", 2), 2);
    want("append-seek0", call(SYS_SEEK, (u64)app, 0, SET), 0);
    want("append-write2", call(SYS_WRITE, (u64)app, (u64)"X", 1), 1);
    want("append-close", call(SYS_CLOSE, (u64)app, 0, 0), 0);
    fd = call(SYS_OPEN_EXISTING, (u64)"/e", 0, 0);
    want("append-reopen", fd, 3);
    expect_bytes("append-content", fd, "abcdeX", 6);
    want("append-close2", call(SYS_CLOSE, (u64)fd, 0, 0), 0);

    /* 两个独立句柄的偏移互不影响 */
    want("off-create", call(SYS_OPEN, (u64)"/off", 0, 0), 3);
    want("off-write", call(SYS_WRITE, 3, (u64)"ABCDEFGH", 8), 8);
    want("off-close", call(SYS_CLOSE, 3, 0, 0), 0);
    long f1 = call(SYS_OPEN_EXISTING, (u64)"/off", 0, 0);
    long f2 = call(SYS_OPEN_EXISTING, (u64)"/off", 0, 0);
    if (f1 < 0 || f2 < 0 || f1 == f2) fail("two-handles", f1 < 0 ? f1 : f2);
    want("h1-read", call(SYS_READ, (u64)f1, (u64)buf, 3), 3);
    if (buf[0] != 'A' || buf[1] != 'B' || buf[2] != 'C') fail("h1-content", buf[0]);
    want("h2-read", call(SYS_READ, (u64)f2, (u64)buf, 2), 2);
    if (buf[0] != 'A' || buf[1] != 'B') fail("h2-content", buf[0]);
    want("h1-rewind", call(SYS_SEEK, (u64)f1, 0, SET), 0);
    want("h1-read1", call(SYS_READ, (u64)f1, (u64)buf, 1), 1);
    if (buf[0] != 'A') fail("h1-rewind-content", buf[0]);
    want("h2-rewind", call(SYS_SEEK, (u64)f2, 0, SET), 0);
    want("h2-read1", call(SYS_READ, (u64)f2, (u64)buf, 1), 1);
    if (buf[0] != 'A') fail("h2-rewind-content", buf[0]);

    /* seek 的 64 位返回值与错误码 */
    want("seek-neg", call(SYS_SEEK, (u64)f1, (u64)-1, SET), -EINVAL);
    want("seek-bad-whence", call(SYS_SEEK, (u64)f1, 0, 9), -EINVAL);
    want("seek-end", call(SYS_SEEK, (u64)f1, 0, END), 8);
    want("seek-end-minus", call(SYS_SEEK, (u64)f1, (u64)-1, END), 7);
    want("seek-cur", call(SYS_SEEK, (u64)f1, 1, CUR), 8);
    want("seek-huge", call(SYS_SEEK, (u64)f1, 0x100000000L, SET), -EINVAL);
    want("seek-bad-fd", call(SYS_SEEK, 99, 0, SET), -EBADF);
    want("close-f1", call(SYS_CLOSE, (u64)f1, 0, 0), 0);
    want("close-f2", call(SYS_CLOSE, (u64)f2, 0, 0), 0);
    say("[fsfile] done\n");
    call(SYS_EXIT, 37, 0, 0);
    for (;;) {}
}
