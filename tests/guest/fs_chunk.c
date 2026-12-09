/* 顺序大文件用小步长写：1 MiB 分成 512 B 写 2048 次，再整文件读回校验。
 * 这条用例专门盯"小块追加不能把文件打散成 56 段 extent"。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_SEEK = 25 };

#define STEP 512u
#define TOTAL (1024u * 1024u)
static u8 buf[8192] __attribute__((aligned(4096)));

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

static u8 pattern(unsigned offset)
{
    return (u8)(offset * 31 + (offset >> 9) * 7 + 0x5a);
}

static void fail(const char *tag, long code)
{
    (void)code;
    say("[chunk] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN, (u64)"/chunk", 0, 0);
    if (fd < 0) fail("open", fd);
    for (unsigned offset = 0; offset < TOTAL; offset += STEP) {
        for (unsigned i = 0; i < STEP; ++i) buf[i] = pattern(offset + i);
        long rc = call(SYS_WRITE, (u64)fd, (u64)buf, STEP);
        if (rc != (long)STEP) fail("write", rc);
    }
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("close", 1);

    fd = call(SYS_OPEN_EXISTING, (u64)"/chunk", 0, 0);
    if (fd < 0) fail("reopen", fd);
    unsigned offset = 0;
    while (offset < TOTAL) {
        long rc = call(SYS_READ, (u64)fd, (u64)buf, 4096);
        if (rc != 4096) fail("read", rc);
        for (unsigned i = 0; i < 4096; ++i)
            if (buf[i] != pattern(offset + i)) fail("content", (long)(offset + i));
        offset += 4096;
    }
    if (call(SYS_READ, (u64)fd, (u64)buf, 1) != 0) fail("eof", 1);
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("close2", 2);
    say("[chunk] 1 MiB written in 512 B steps and verified\n");
    call(SYS_EXIT, 37, 0, 0);
}
