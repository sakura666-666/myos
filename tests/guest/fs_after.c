/* 涓婁竴涓繘绋嬬暀涓?5 MiB 鐨勫欢杩熷洖鏀跺潡锛涜繖閲屽啀鍐?4 MiB 骞惰鍥炴牎楠屻€? * 鑻ラ€€鍑鸿矾寰勬病鏈夎嚜鍔ㄥ叧闂彞鏌勶紝杩欐鍐欏叆浼氬洜绌洪棿涓嶈冻澶辫触銆?*/
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_SEEK = 25 };

#define BLOCKS (4 * 256) /* 4 MiB */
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
    u32 seed = 0x51ed270bu ^ (block * 2654435761u);
    for (unsigned i = 0; i < 1024; ++i) words[i] = seed + i * 0x9e3779b9u;
}

static void fail(const char *tag, long code)
{
    (void)code;
    say("[fsafter] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN, (u64)"/ok", 0, 0);
    if (fd < 0) fail("open", fd);
    u32 *words = (u32 *)buf;
    for (unsigned block = 0; block < BLOCKS; ++block) {
        fill(words, block);
        long rc = call(SYS_WRITE, (u64)fd, (u64)buf, 4096);
        if ((rc) != 4096) fail("write", rc);
    }
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("close", 1);
    fd = call(SYS_OPEN_EXISTING, (u64)"/ok", 0, 0);
    if (fd < 0) fail("reopen", fd);
    if (call(SYS_SEEK, (u64)fd, 0, 0) != 0) fail("seek", 3);
    for (unsigned block = 0; block < BLOCKS; ++block) {
        long rc = call(SYS_READ, (u64)fd, (u64)buf, 4096);
        if (rc != 4096) fail("read", rc);
        fill((u32 *)(buf + 4096), block); /* 鏈熸湜鍊煎啓鍒板悗鍗婇〉锛岄伩鍏嶈鐩栧垰璇诲埌鐨勬暟鎹?*/
        const u32 *got = (const u32 *)buf;
        const u32 *expect = (const u32 *)(buf + 4096);
        for (unsigned i = 0; i < 1024; ++i)
            if (got[i] != expect[i]) fail("content", block);
    }
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("close2", 2);
    say("[fsafter] reclaimed 5 MiB, wrote and verified 4 MiB\n");
    call(SYS_EXIT, 37, 0, 0);
}
