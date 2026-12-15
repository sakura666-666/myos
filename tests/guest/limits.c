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
static volatile u8 seed=43;
static void stop(long status) {
    call(SYS_EXIT,status,0,0);
    for (;;) {}
}
void _start(void) {
    long pids[7];
    for (int i=0;i<7;i++) {
        long pid=call(FORK,0,0,0);
        if (pid<0) fail("fork",pid);
        if (!pid) stop(40+i);
        pids[i]=pid;
    }
    want("full",call(FORK,0,0,0),-12);
    /* Zombies may already have released swap slots, so process-table
       exhaustion is checked separately from exec's backing requirement. */
    for (int i=6;i>=0;i--) want("wait-reverse",call(WAIT,pids[i],0,0),40+i);
    want("data",seed,43);
    long a=call(MAP,128*4096,0,0);
    if (a<0) fail("capacity",a);
    want("over",call(MAP,1,0,0),-12);
    want("misaligned",call(UNMAP,a+1,4096,0),-22);
    want("wrap",call(UNMAP,~4095UL,4096,0),-22);
    for (int i=0;i<128;i++) ((volatile u8 *)a)[4096*i]=i;
    want("gap",call(UNMAP,a+4096,4096,0),0);
    long child=call(FORK,0,0,0);
    if (child<0) fail("fork-boundary",child);
    if (!child) {
        ((volatile u8 *)a)[4096]=1;
        stop(90);
    }
    want("hole-trap",call(WAIT,child,0,0),-22);
    child=call(FORK,0,0,0);
    if (child<0) fail("fork-boundary",child);
    if (!child) {
        *(volatile u8 *)0x401ef000UL=1;
        stop(91);
    }
    want("guard",call(WAIT,child,0,0),-22);
    long fd=call(SYS_OPEN_TRUNC,(u64)"/refs",0,0);
    want("open",fd,3);
    for (int i=4;i<=18;i++) want("refs",call(DUP,fd,0,0),i);
    want("table-full",call(DUP,fd,0,0),-28);
    want("unlink",call(SYS_UNLINK,(u64)"/refs",0,0),0);
    child=call(FORK,0,0,0);
    if (child<0) fail("fork-boundary",child);
    if (!child) {
        for(int j=3;j<=18;j++) want("close",call(SYS_CLOSE,j,0,0),0);
        stop(71);
    }
    want("child",call(WAIT,child,0,0),71);
    want("still-live",call(SYS_WRITE,fd,(u64)"x",1),1);
    want("cursor",call(SYS_SEEK,18,0,1),1);
    say("[limits] done\n");
    stop(37);
}
