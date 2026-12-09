/* 鎵撳紑鏂囦欢銆佸啓鍏?5 MiB銆乽nlink 鍚庝笉 close 鐩存帴閫€鍑猴細
 * 鍐呮牳蹇呴』鍦ㄨ繘绋嬮€€鍑烘椂鑷姩鍏抽棴鍙ユ焺骞跺洖鏀?unlink 寤惰繜閲婃斁鐨勫潡銆?*/
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_CLOSE = 6, SYS_UNLINK = 24, ENOSPC = 28 };

#define BLOCKS (5 * 256) /* 5 MiB / 4 KiB */
static u8 buf[4096] __attribute__((aligned(4096)));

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
    say("[fshold] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, code ? -code : 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    long fd = call(SYS_OPEN, (u64)"/ghost", 0, 0);
    if (fd < 0) fail("open", fd);
    u32 *words = (u32 *)buf;
    for (unsigned block = 0; block < BLOCKS; ++block) {
        fill(words, block);
        long rc = call(SYS_WRITE, (u64)fd, (u64)buf, 4096);
        if (rc != 4096) fail("write", rc == -ENOSPC ? ENOSPC : rc);
    }
    if (call(SYS_UNLINK, (u64)"/ghost", 0, 0) != 0) fail("unlink", 1);
    say("[fshold] wrote 5 MiB and unlinked, exiting without close\n");
    /* 鏁呮剰涓嶈皟鐢?SYS_CLOSE锛氬彞鏌勪笌寤惰繜鍥炴敹蹇呴』鐢辫繘绋嬮€€鍑鸿矾寰勫鐞嗐€?*/
    call(SYS_EXIT, 37, 0, 0);
    for (;;) {}
}
