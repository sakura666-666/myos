/* 目录 ABI 自测：多级目录、列目录、改名、跨目录移动、删除与相关错误码。
 * 依赖的系统调用编号与错误码见 README「系统调用 ABI」一节。 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_MKDIR = 21, SYS_DIRLIST = 22, SYS_RENAME = 23,
       SYS_UNLINK = 24 };
enum { ENOENT = 2, EEXIST = 17, ENOTDIR = 20, EISDIR = 21, EINVAL = 22, ENOTEMPTY = 39 };

static u8 buf[64] __attribute__((aligned(4096)));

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

static void number(long value)
{
    char out[24];
    unsigned n = 0;
    unsigned long magnitude = (unsigned long)value;
    if (value < 0) { out[n++] = '-'; magnitude = 0 - magnitude; }
    char rev[24];
    unsigned k = 0;
    do { rev[k++] = (char)('0' + magnitude % 10); magnitude /= 10; } while (magnitude);
    while (k) out[n++] = rev[--k];
    call(SYS_WRITE, 1, (u64)out, n);
}

static void fail(const char *tag, long actual)
{
    say("[fsdir] FAIL ");
    say(tag);
    say(" actual=");
    number(actual);
    say("\n");
    call(SYS_EXIT, 1, 0, 0);
    for (;;) {}
}

static void want(const char *tag, long actual, long expected)
{
    if (actual != expected) fail(tag, actual);
}

void _start(void)
{
    /* 多级目录与 mkdir 错误码 */
    want("mkdir-a", call(SYS_MKDIR, (u64)"/a", 0, 0), 0);
    want("mkdir-ab", call(SYS_MKDIR, (u64)"/a/b", 0, 0), 0);
    want("mkdir-abc", call(SYS_MKDIR, (u64)"/a/b/c", 0, 0), 0);
    want("mkdir-existing", call(SYS_MKDIR, (u64)"/a", 0, 0), -EEXIST);
    want("mkdir-no-parent", call(SYS_MKDIR, (u64)"/a/x/y", 0, 0), -ENOENT);

    /* 一个文件一个目录，用来测 ENOTDIR / EISDIR */
    long fd = call(SYS_OPEN, (u64)"/a/b/c/f", 0, 0);
    want("create-file", fd, 3);
    want("write-file", call(SYS_WRITE, (u64)fd, (u64)"hello", 5), 5);
    want("close-file", call(SYS_CLOSE, (u64)fd, 0, 0), 0);
    fd = call(SYS_OPEN, (u64)"/a/b/c/x", 0, 0);
    want("create-plain", fd, 3);
    want("close-plain", call(SYS_CLOSE, (u64)fd, 0, 0), 0);
    want("mkdir-under-file", call(SYS_MKDIR, (u64)"/a/b/c/x/y", 0, 0), -ENOTDIR);
    want("dirlist-file", call(SYS_DIRLIST, (u64)"/a/b/c/x", 0, 0), -ENOTDIR);
    want("open-under-file", call(SYS_OPEN, (u64)"/a/b/c/x/y", 0, 0), -ENOTDIR);

    /* 列目录：宿主机核对串口行 */
    want("dirlist-a", call(SYS_DIRLIST, (u64)"/a", 0, 0), 0);
    want("dirlist-abc", call(SYS_DIRLIST, (u64)"/a/b/c", 0, 0), 0);

    /* 改名与跨目录移动 */
    want("rename-file", call(SYS_RENAME, (u64)"/a/b/c/f", (u64)"/a/b/g", 0), 0);
    want("open-moved", call(SYS_OPEN_EXISTING, (u64)"/a/b/g", 0, 0), 3);
    fd = 3;
    want("read-moved", call(SYS_READ, (u64)fd, (u64)buf, 5), 5);
    if (buf[0] != 'h' || buf[1] != 'e' || buf[2] != 'l' || buf[3] != 'l' || buf[4] != 'o')
        fail("moved-content", buf[0]);
    want("close-moved", call(SYS_CLOSE, (u64)fd, 0, 0), 0);
    want("old-name-gone", call(SYS_OPEN_EXISTING, (u64)"/a/b/c/f", 0, 0), -ENOENT);

    want("rename-dir", call(SYS_RENAME, (u64)"/a/b", (u64)"/z", 0), 0);
    want("open-subtree", call(SYS_OPEN_EXISTING, (u64)"/z/g", 0, 0), 3);
    want("close-subtree", call(SYS_CLOSE, 3, 0, 0), 0);
    want("old-subtree-gone", call(SYS_OPEN_EXISTING, (u64)"/a/b/c/x", 0, 0), -ENOENT);
    want("move-into-subdir", call(SYS_RENAME, (u64)"/z/g", (u64)"/z/c/g2", 0), 0);
    want("open-renamed", call(SYS_OPEN_EXISTING, (u64)"/z/c/g2", 0, 0), 3);
    want("close-renamed", call(SYS_CLOSE, 3, 0, 0), 0);
    want("dirlist-z", call(SYS_DIRLIST, (u64)"/z", 0, 0), 0);

    /* 删除与非法操作 */
    want("unlink-file", call(SYS_UNLINK, (u64)"/z/c/g2", 0, 0), 0);
    want("unlink-gone", call(SYS_OPEN_EXISTING, (u64)"/z/c/g2", 0, 0), -ENOENT);
    want("unlink-nonempty", call(SYS_UNLINK, (u64)"/z", 0, 0), -ENOTEMPTY);
    want("move-into-self", call(SYS_RENAME, (u64)"/z", (u64)"/z/c/z2", 0), -EINVAL);
    want("rename-onto-existing", call(SYS_RENAME, (u64)"/z", (u64)"/z/c", 0), -EEXIST);
    want("unlink-missing", call(SYS_UNLINK, (u64)"/nope", 0, 0), -ENOENT);
    want("open-dir", call(SYS_OPEN_EXISTING, (u64)"/z/c", 0, 0), -EISDIR);
    want("unlink-root", call(SYS_UNLINK, (u64)"/", 0, 0), -EINVAL);
    say("[fsdir] done\n");
    call(SYS_EXIT, 37, 0, 0);
    for (;;) {}
}
