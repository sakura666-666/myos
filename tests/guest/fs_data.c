/* 读取并逐字节校验 /data；挂载被拒绝时这里会拿到 -EINVAL。 */
typedef unsigned long u64;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_READ = 5, SYS_CLOSE = 6, SYS_OPEN_EXISTING = 13 };
static u8 buf[1024] __attribute__((aligned(4096)));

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

static void fail(const char *tag)
{
    say("[data] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN_EXISTING, (u64)"/data", 0, 0);
    if (fd < 0) fail("open");
    if (call(SYS_READ, (u64)fd, (u64)buf, 1024) != 1024) fail("read");
    for (unsigned i = 0; i < 1024; ++i)
        if (buf[i] != (u8)(i * 7 + 11)) fail("content");
    call(SYS_CLOSE, (u64)fd, 0, 0);
    say("[data] /data verified\n");
    call(SYS_EXIT, 37, 0, 0);
}
