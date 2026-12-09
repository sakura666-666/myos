/* 重启后校验与换页并发写入的 /concurrent（4 MiB）。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_READ = 5, SYS_CLOSE = 6, SYS_OPEN_EXISTING = 13,
       SYS_SEEK = 25 };

#define BLOCKS (4 * 256)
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

static void fill(u32 *words, unsigned block)
{
    u32 seed = 0x51ed270b ^ (block * 2654435761u);
    for (unsigned i = 0; i < 1024; ++i) words[i] = seed + i * 0x9e3779b9u;
}

static void fail(const char *tag)
{
    say("[pagecheck] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN_EXISTING, (u64)"/concurrent", 0, 0);
    if (fd < 0) fail("open");
    if (call(SYS_SEEK, (u64)fd, 0, 0) != 0) fail("seek");
    for (unsigned block = 0; block < BLOCKS; ++block) {
        if (call(SYS_READ, (u64)fd, (u64)buf, 4096) != 4096) fail("read");
        fill((u32 *)(buf + 4096), block);
        const u32 *got = (const u32 *)buf, *expect = (const u32 *)(buf + 4096);
        for (unsigned i = 0; i < 1024; ++i)
            if (got[i] != expect[i]) fail("content");
    }
    call(SYS_CLOSE, (u64)fd, 0, 0);
    say("[pagecheck] concurrent 4 MiB verified after reboot\n");
    call(SYS_EXIT, 37, 0, 0);
}
