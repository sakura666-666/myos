/* 鍐欐弧鏁版嵁鐩?-> 璁板綍瀹為檯瀛楄妭鏁?-> 鍒犻櫎 -> 閲嶆柊鍐欏叆 3 MiB 涓?marker銆? * 閲嶅惎鍚庣敱 fs_verify.c 鏍￠獙锛岀敤鏉ヨ瘉鏄?鍒犻櫎纭疄鑵惧嚭浜嗙┖闂淬€佷笖璺ㄩ噸鍚竴鑷?銆?*/
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_CLOSE = 6, SYS_UNLINK = 24, ENOSPC = 28 };

#define BULK_BLOCKS (3 * 256) /* 3 MiB */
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

static void field(const char *key, u64 value)
{
    say(key);
    char rev[24];
    unsigned n = 0;
    if (!value) rev[n++] = '0';
    while (value) { rev[n++] = (char)('0' + value % 10); value /= 10; }
    char out[24];
    for (unsigned i = 0; i < n; ++i) out[i] = rev[n - 1 - i];
    call(SYS_WRITE, 1, (u64)out, n);
}

static void fill(u32 *words, unsigned file, unsigned block)
{
    u32 seed = ((u32)file << 24) ^ (block * 2654435761u);
    for (unsigned i = 0; i < 1024; ++i) words[i] = seed + i * 0x9e3779b9u;
}

static void fail(const char *tag, long code)
{
    (void)code;
    say("[fsfill] FAIL ");
    say(tag);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

void _start(void)
{
    u32 *words = (u32 *)buf;
    long fd = call(SYS_OPEN, (u64)"/big", 0, 0);
    if (fd < 0) fail("open", fd);
    u64 blocks = 0;
    for (;;) {
        fill(words, 0, (unsigned)blocks);
        long rc = call(SYS_WRITE, (u64)fd, (u64)buf, 4096);
        if (rc == -ENOSPC) break;
        if (rc != 4096) fail("write", rc);
        ++blocks;
        if (blocks > 100000) fail("runaway", (long)blocks);
    }
    if (call(SYS_CLOSE, (u64)fd, 0, 0)) fail("close", 1);
    say("[fsfill] ");
    field("blocks=", blocks);
    field(" bytes=", blocks * 4096);
    say("\n");
    /* 鍒犻櫎鍐欐弧鐨勬枃浠讹紝绌洪棿搴斿綋绔嬪埢鍙敤銆?*/
    if (call(SYS_UNLINK, (u64)"/big", 0, 0)) fail("unlink", 2);
    long bulk = call(SYS_OPEN, (u64)"/bulk", 0, 0);
    if (bulk < 0) fail("bulk-open", bulk);
    for (unsigned block = 0; block < BULK_BLOCKS; ++block) {
        fill(words, 1, block);
        long rc = call(SYS_WRITE, (u64)bulk, (u64)buf, 4096);
        if (rc != 4096) fail("bulk-write", rc);
    }
    if (call(SYS_CLOSE, (u64)bulk, 0, 0)) fail("bulk-close", 3);
    long marker = call(SYS_OPEN, (u64)"/marker", 0, 0);
    if (marker < 0) fail("marker-open", marker);
    for (unsigned i = 0; i < 64; ++i) buf[i] = (u8)(0x40 + (i * 7 + 5) % 60);
    if (call(SYS_WRITE, (u64)marker, (u64)buf, 64) != 64) fail("marker-write", 4);
    if (call(SYS_CLOSE, (u64)marker, 0, 0)) fail("marker-close", 5);
    say("[fsfill] rewrote 3 MiB after unlink\n");
    call(SYS_EXIT, 37, 0, 0);
}
