/* Address space and process lifecycle contracts. */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

enum { SYS_WRITE = 1, SYS_EXIT = 2, SYS_OPEN = 4, SYS_READ = 5, SYS_CLOSE = 6,
       SYS_OPEN_EXISTING = 13, SYS_UNLINK = 24, SYS_SEEK = 25, SYS_OPEN_TRUNC = 27 };
enum { ENOENT = 2, EBADF = 9 };
enum { SET = 0 };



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
    say("[contracts] FAIL ");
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

enum { WAIT=9, MAP=29, UNMAP=30, FORK=31, EXEC=32, DUP=33, PPID=34 };
__attribute__((noinline)) static long grow(unsigned depth) {
    volatile u8 space[2048];
    space[0]=depth;
    space[2047]=1;
    long result=depth ? grow(depth-1) : 0;
    return result+space[0]+space[2047];
}

static volatile u8 data[40*4096];
void _start(void) {
    want("stack",grow(12),91);
    for (unsigned i=0;i<40;++i) data[4096*i]=i+1;
    want("empty",call(MAP,0,0,0),-22);
    long a=call(MAP,12288,0,0);
    if (a<0) fail("map",a);
    volatile u8 *p=(volatile u8 *)a;
    want("zero",p[4097],0);
    p[4097]=99;
    want("partial",call(UNMAP,a+4096,4096,0),0);
    want("hole",call(UNMAP,a,12288,0),-22);
    want("reuse",call(MAP,4096,0,0),a+4096);
    want("cleared",p[4097],0);
    p[0]=55;
    long fd=call(SYS_OPEN_TRUNC,(u64)"/contract",0,0);
    want("open",fd,3);
    long alias=call(DUP,fd,0,0);
    want("dup",alias,4);
    want("write",call(SYS_WRITE,alias,(u64)"ab",2),2);
    want("close",call(SYS_CLOSE,alias,0,0),0);
    want("reset",call(SYS_SEEK,fd,0,0),0);
    want("bad-exec",call(EXEC,(u64)"absent.elf",0,0),-2);
    long parent=call(7,0,0,0);
    long pid=call(FORK,0,0,0);
    if (pid<0) fail("fork",pid);
    if (!pid) {
        want("parent",call(PPID,0,0,0),parent);
        want("inherited",p[0],55);
        for (unsigned i=0;i<40;++i) want("snapshot",data[i*4096],i+1);
        data[0]=42;
        p[0]=88;
        want("fd-read",call(SYS_READ,fd,a+4095,2),2);
        want("cross-page",p[4096],'b');
        want("child-seek",call(SYS_SEEK,fd,1,0),1);
        call(EXEC,(u64)"diskhello.elf",0,0);
        fail("exec-returned",0);
    }
    for (volatile unsigned i=0;i<30000;++i) {}
    want("wait",call(WAIT,pid,0,0),7);
    want("reap",call(WAIT,pid,0,0),-22);
    want("shared",call(SYS_SEEK,fd,0,1),1);
    want("private",p[0],55);
    want("isolated",data[0],1);
    want("unlink",call(SYS_UNLINK,(u64)"/contract",0,0),0);
    want("close-parent",call(SYS_CLOSE,fd,0,0),0);
    fd=call(SYS_OPEN_TRUNC,(u64)"/pressure",0,0);
    want("cache-open",fd,3);
    for (unsigned i=0;i<270;++i) {
        p[0]=i;
        want("cache-store",call(SYS_WRITE,fd,a,4096),4096);
    }
    want("seek-start",call(SYS_SEEK,fd,0,0),0);
    for (unsigned i=0;i<270;++i) {
        want("cache-load",call(SYS_READ,fd,a,4096),4096);
        want("cold-byte",p[0],(u8)i);
    }
    want("drop",call(SYS_CLOSE,fd,0,0),0);
    want("remove",call(SYS_UNLINK,(u64)"/pressure",0,0),0);
    want("free",call(UNMAP,a,12288,0),0);
    say("[contracts] done\n");
    call(SYS_EXIT,37,0,0);
}
