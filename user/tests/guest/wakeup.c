/* Fixed two-second service window shared by one periodic client and four CPU workers. */
typedef unsigned long word;
enum { WRITE=1, EXIT=2, OPEN=4, READ=5, CLOSE=6, GETPID=7, SPAWN=8, WAIT=9, SLEEP=10 };
enum { WORKERS=4, SAMPLES=20, TICKS_PER_MS=10000 };
static long sys(word nr, word x, word y, word z) {
    register word a0 asm("a0")=x, a1 asm("a1")=y, a2 asm("a2")=z, a7 asm("a7")=nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a1),"r"(a2),"r"(a7) : "memory");
    return (long)a0;
}
static word now(void) { word n; asm volatile("rdtime %0":"=r"(n)::"memory"); return n; }
static __attribute__((noreturn)) void finish(word status) {
    sys(EXIT,status,0,0); __builtin_unreachable();
}
#ifdef WAKE_SCAN
static volatile unsigned char pages[64][4096] __attribute__((aligned(4096)));
#endif

void _start(void) {
    word start;
    long fd=sys(OPEN,(word)"/wake-window",0,0);
    if (fd<0) finish(1);
#ifdef WAKE_WORKER
    if (sys(READ,fd,(word)&start,sizeof(start))!=sizeof(start)) finish(2);
    sys(CLOSE,fd,0,0);
#ifdef WAKE_WRITER
    /* Each worker claims a distinct root file through its child PID. */
    char path[]="/wake-0";
    long pid=sys(GETPID,0,0,0);
    if (pid<1 || pid>9) finish(2);
    path[6]=(char)('0'+pid);
    volatile unsigned char payload[64];
    for (unsigned i=0;i<sizeof(payload);++i) payload[i]=(unsigned char)(pid+i);
#endif
    if (now()>=start) finish(2);
    while (now()<start) {}
    word chunks=0;
    while (now()<start+2000*TICKS_PER_MS) {
#ifdef WAKE_SCAN
        if (pages[chunks % 64][0] != 0) finish(2);
#elif defined(WAKE_WRITER)
        long out=sys(OPEN,(word)path,0,0);
        payload[0]=(char)chunks;
        if (out<0 || sys(WRITE,out,(word)payload,sizeof(payload))!=sizeof(payload) ||
            sys(CLOSE,out,0,0)) finish(2);
#else
        word left=1024;
        asm volatile("1: addi %0,%0,-1; bnez %0,1b":"+r"(left)::"memory");
#endif
        ++chunks;
    }
    finish(chunks);
#else
    start=now()+200*TICKS_PER_MS;
    if (sys(WRITE,fd,(word)&start,sizeof(start))!=sizeof(start)) finish(3);
    sys(CLOSE,fd,0,0);
    long pid[WORKERS];
    for (unsigned i=0;i<WORKERS;++i) {
        pid[i]=sys(SPAWN,(word)"wakecpu.elf",0,0);
        if (pid[i]<=0) finish(4);
    }
    while (now()<start) {}
    word values[SAMPLES+WORKERS];
    for (unsigned i=0;i<SAMPLES;++i) {
        word before=now();
        if (sys(SLEEP,1,0,0)) finish(5);
        word after=now();
        if (after-before<TICKS_PER_MS || after>=start+2000*TICKS_PER_MS) finish(6);
        values[i]=after-before-TICKS_PER_MS;
    }
    for (unsigned i=0;i<WORKERS;++i) {
        long count=sys(WAIT,pid[i],0,0);
        if (count<=4) finish(7);
        values[SAMPLES+i]=count;
    }
    for (unsigned i=0;i<SAMPLES+WORKERS;++i) {
        char line[32], *p=line+sizeof(line);
        word value=values[i];
        *--p='\n';
        do { *--p=(char)('0'+value%10); value/=10; } while(value);
        *--p=' '; *--p=i<SAMPLES?'L':'W'; *--p='@';
        if (sys(WRITE,1,(word)p,line+sizeof(line)-p)<0) finish(8);
    }
    finish(37);
#endif
}
