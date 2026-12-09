/* 掉电后的校验：/keep 必须逐字节完好，并且还能继续新建写入。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_SEEK = 25 };

#define KEEP_BLOCKS (2 * 256)
#define AFTER_BLOCKS (128) /* 512 KiB */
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

static void fill(u32 *words, u32 salt, unsigned block)
{
    u32 seed = salt ^ (block * 2654435761u);
    for (unsigned i = 0; i < 1024; ++i) words[i] = seed + i * 0x9e3779b9u;
}

static void fail(const char *tag)
{
    say("[powercheck] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN_EXISTING, (u64)"/keep", 0, 0);
    if (fd < 0) fail("open-keep");
    for (unsigned block = 0; block < KEEP_BLOCKS; ++block) {
        if (call(SYS_READ, (u64)fd, (u64)buf, 4096) != 4096) fail("read-keep");
        fill((u32 *)(buf + 4096), 0x1234abcd, block);
        const u32 *got = (const u32 *)buf, *expect = (const u32 *)(buf + 4096);
        for (unsigned i = 0; i < 1024; ++i)
            if (got[i] != expect[i]) fail("content-keep");
    }
    call(SYS_CLOSE, (u64)fd, 0, 0);

    /* 掉电之后仍然要能新建文件并写入。 */
    fd = call(SYS_OPEN, (u64)"/after", 0, 0);
    if (fd < 0) fail("open-after");
    for (unsigned block = 0; block < AFTER_BLOCKS; ++block) {
        fill((u32 *)buf, 0x2f9e1d3b, block);
        if (call(SYS_WRITE, (u64)fd, (u64)buf, 4096) != 4096) fail("write-after");
    }
    call(SYS_CLOSE, (u64)fd, 0, 0);
    fd = call(SYS_OPEN_EXISTING, (u64)"/after", 0, 0);
    if (fd < 0) fail("reopen-after");
    for (unsigned block = 0; block < AFTER_BLOCKS; ++block) {
        if (call(SYS_READ, (u64)fd, (u64)buf, 4096) != 4096) fail("read-after");
        fill((u32 *)(buf + 4096), 0x2f9e1d3b, block);
        const u32 *got = (const u32 *)buf, *expect = (const u32 *)(buf + 4096);
        for (unsigned i = 0; i < 1024; ++i)
            if (got[i] != expect[i]) fail("content-after");
    }
    call(SYS_CLOSE, (u64)fd, 0, 0);
    say("[powercheck] keep intact, new writes ok\n");
    call(SYS_EXIT, 37, 0, 0);
}
