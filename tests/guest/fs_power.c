/* 掉电测试：先写 /keep 并 close，再开始写 /torn；宿主在第二个文件写到一半时直接杀掉 QEMU。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_CLOSE = 6 };

#define KEEP_BLOCKS (2 * 256) /* 2 MiB */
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

static void fill(u32 *words, u32 salt, unsigned block)
{
    u32 seed = salt ^ (block * 2654435761u);
    for (unsigned i = 0; i < 1024; ++i) words[i] = seed + i * 0x9e3779b9u;
}

void _start(void)
{
    u32 *words = (u32 *)buf;
    long fd = call(SYS_OPEN, (u64)"/keep", 0, 0);
    if (fd < 0) { say("[power] FAIL open-keep\n"); call(SYS_EXIT, 1, 0, 0); for (;;) {} }
    for (unsigned block = 0; block < KEEP_BLOCKS; ++block) {
        fill(words, 0x1234abcd, block);
        if (call(SYS_WRITE, (u64)fd, (u64)buf, 4096) != 4096) {
            say("[power] FAIL write-keep\n");
            call(SYS_EXIT, 1, 0, 0);
            for (;;) {}
        }
    }
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) { say("[power] FAIL close-keep\n"); call(SYS_EXIT, 1, 0, 0); for (;;) {} }
    say("[power] keep closed\n");

    /* 从这里开始写第二个文件：宿主收到上面的标记后等待片刻直接杀 QEMU。 */
    fd = call(SYS_OPEN, (u64)"/torn", 0, 0);
    if (fd < 0) { say("[power] FAIL open-torn\n"); call(SYS_EXIT, 1, 0, 0); for (;;) {} }
    for (unsigned block = 0;; ++block) {
        fill(words, 0x7ea5c001, block);
        if (call(SYS_WRITE, (u64)fd, (u64)buf, 4096) != 4096) {
            say("[power] FAIL write-torn\n");
            call(SYS_EXIT, 1, 0, 0);
            for (;;) {}
        }
    }
}
