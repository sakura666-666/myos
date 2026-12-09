/* 閲嶅惎鍚庢牎楠?fsfill 鐣欎笅鐨?/bulk锛? MiB锛変笌 /marker锛?4 B锛夐€愬瓧鑺備竴鑷淬€?*/
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_READ = 5, SYS_CLOSE = 6, SYS_OPEN_EXISTING = 13,
       SYS_SEEK = 25 };

#define BULK_BLOCKS (3 * 256)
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

static void fill(u32 *words, unsigned file, unsigned block)
{
    u32 seed = ((u32)file << 24) ^ (block * 2654435761u);
    for (unsigned i = 0; i < 1024; ++i) words[i] = seed + i * 0x9e3779b9u;
}

static void fail(const char *tag, long code)
{
    (void)code;
    say("[fsverify] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN_EXISTING, (u64)"/bulk", 0, 0);
    if (fd < 0) fail("bulk-open", fd);
    if (call(SYS_SEEK, (u64)fd, 0, 0) != 0) fail("bulk-seek", 1);
    for (unsigned block = 0; block < BULK_BLOCKS; ++block) {
        long rc = call(SYS_READ, (u64)fd, (u64)buf, 4096);
        if (rc != 4096) fail("bulk-read", rc);
        fill((u32 *)(buf + 4096), 1, block);
        const u32 *got = (const u32 *)buf;
        const u32 *expect = (const u32 *)(buf + 4096);
        for (unsigned i = 0; i < 1024; ++i)
            if (got[i] != expect[i]) fail("bulk-content", block);
    }
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("bulk-close", 2);

    fd = call(SYS_OPEN_EXISTING, (u64)"/marker", 0, 0);
    if (fd < 0) fail("marker-open", fd);
    long rc = call(SYS_READ, (u64)fd, (u64)buf, 64);
    if (rc != 64) fail("marker-read", rc);
    for (unsigned i = 0; i < 64; ++i)
        if (buf[i] != (u8)(0x40 + (i * 7 + 5) % 60)) fail("marker-content", i);
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("marker-close", 3);
    say("[fsverify] bulk 3 MiB + marker verified after reboot\n");
    call(SYS_EXIT, 37, 0, 0);
}
