/* 写入 1 KiB 的 /data，供挂载策略测试读取（单份超级块损坏后仍应读到正确数据）。 */
typedef unsigned long u64;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_CLOSE = 6 };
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

void _start(void)
{
    for (unsigned i = 0; i < 1024; ++i) buf[i] = (u8)(i * 7 + 11);
    long fd = call(SYS_OPEN, (u64)"/data", 0, 0);
    if (fd < 0) { say("[seed] FAIL open\n"); call(SYS_EXIT, 1, 0, 0); for (;;) {} }
    if (call(SYS_WRITE, (u64)fd, (u64)buf, 1024) != 1024) {
        say("[seed] FAIL write\n");
        call(SYS_EXIT, 1, 0, 0);
        for (;;) {}
    }
    call(SYS_CLOSE, (u64)fd, 0, 0);
    say("[seed] /data written\n");
    call(SYS_EXIT, 37, 0, 0);
}
