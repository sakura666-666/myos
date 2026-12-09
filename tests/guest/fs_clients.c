/* Independent local filesystem clients. Test-only, single hart. */
typedef unsigned long u64;
typedef unsigned char u8;

enum { WRITE=1, EXIT=2, OPEN=4, READ=5, CLOSE=6, PID=7, SPAWN=8, WAIT=9, SLEEP=10, OPEN_EXISTING=13 };
enum { PAYLOAD=64, LEAD=2000000, WINDOW=5000000, QUIET_GUARD=1000000 };
struct report { u64 begin, end, first, work_end, batches; };

static long call(u64 nr, u64 a, u64 b, u64 c)
{
    register u64 x0 asm("a0")=a, x1 asm("a1")=b, x2 asm("a2")=c, x7 asm("a7")=nr;
    asm volatile("ecall" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x7) : "memory");
    return (long)x0;
}
static u64 now(void)
{
    u64 t;
    asm volatile("rdtime %0" : "=r"(t) :: "memory");
    return t;
}
static __attribute__((noreturn)) void stop(u64 code)
{
    call(EXIT,code,0,0);
    __builtin_unreachable();
}
#if FS_CLIENTS == 0
static void until(u64 t)
{
    while (now()<t)
        call(SLEEP,1,0,0);
}
#endif
static long transfer(const char *name, u64 open_op, u64 io, void *data, u64 count)
{
    long fd=call(open_op,(u64)name,0,0);
    if (fd<0) return fd;
    long rc=call(io,(u64)fd,(u64)data,count);
    if (call(CLOSE,(u64)fd,0,0)!=0) stop(81);
    return rc;
}
static void path(char out[5], char type, unsigned pid)
{
    out[0]='/'; out[1]='c'; out[2]=type; out[3]=(char)('0'+pid); out[4]=0;
}
static const char gate[]="/fs-client-gate";

#if FS_CLIENTS == 0
static void fill(u8 *buf, u8 value)
{
    for (unsigned i=0;i<PAYLOAD;++i) buf[i]=(u8)(value+i);
}
static void check(const u8 *buf, u8 value)
{
    for (unsigned i=0;i<PAYLOAD;++i)
        if (buf[i]!=(u8)(value+i)) stop(84);
}

void _start(void)
{
    long pid=call(PID,0,0,0);
    if (pid<2 || pid>5) stop(82);
    char name[5], result[5];
    path(name,'f',(unsigned)pid); path(result,'r',(unsigned)pid);
    u8 buf[PAYLOAD];
    u8 value=(u8)pid;
    fill(buf,value);
    if (transfer(name,OPEN,WRITE,buf,PAYLOAD)!=PAYLOAD) stop(83);
    struct report report={0};
    u64 clock_limit=now()+30000000;
    while (transfer(gate,OPEN_EXISTING,READ,&report.begin,sizeof(report.begin))!=(long)sizeof(report.begin)) {
        if (now()>clock_limit) stop(85);
        call(SLEEP,1,0,0);
    }
    report.end=report.begin+WINDOW;
    until(report.begin);
    report.first=now();
    while (now()<report.end) {
        for (unsigned i=0;i<7;++i) {
            if (transfer(name,OPEN_EXISTING,READ,buf,PAYLOAD)!=PAYLOAD) stop(86);
            check(buf,value);
        }
        fill(buf,++value);
        if (transfer(name,OPEN_EXISTING,WRITE,buf,PAYLOAD)!=PAYLOAD) stop(87);
        if (now()<=report.end) ++report.batches;
    }
    report.work_end=now();
    if (!report.batches || report.work_end>=report.end+QUIET_GUARD) stop(88);
    /* No UART/publishing until every valid measurement interval is over. */
    until(report.end+QUIET_GUARD);
    if (transfer(name,OPEN_EXISTING,READ,buf,PAYLOAD)!=PAYLOAD) stop(86);
    check(buf,value);
    if (transfer(result,OPEN,WRITE,&report,sizeof(report))!=(long)sizeof(report)) stop(89);
    stop(37);
}
#else
static char *append(char *out, const char *p)
{
    while (*p) *out++=*p++;
    return out;
}
static char *number(char *out, u64 n)
{
    char buf[21];
    unsigned i=0;
    do { buf[i++]=(char)('0'+n%10); n/=10; } while (n);
    while (i) *out++=buf[--i];
    return out;
}
static void dump(unsigned pid, const struct report *r)
{
    char line[175],*p=line;
    p=number(append(p,"[fsclient] pid="),pid);
    p=number(append(p," begin="),r->begin);
    p=number(append(p," end="),r->end);
    p=number(append(p," first="),r->first);
    p=number(append(p," work_end="),r->work_end);
    p=number(append(p," batches="),r->batches);
    *p++='\n';
    call(WRITE,1,(u64)line,(u64)(p-line));
}
void _start(void)
{
    long children[FS_CLIENTS];
    for (unsigned i=0;i<FS_CLIENTS;++i) {
        children[i]=call(SPAWN,(u64)"fsclwork.elf",0,0);
        if (children[i]!=(long)i+2) stop(90);
    }
    u64 start=now()+LEAD;
    if (transfer(gate,OPEN,WRITE,&start,sizeof(start))!=(long)sizeof(start)) stop(91);
    for (unsigned i=0;i<FS_CLIENTS;++i)
        if (call(WAIT,(u64)children[i],0,0)!=37) stop(92);
    for (unsigned i=0;i<FS_CLIENTS;++i) {
        char name[5];
        struct report report;
        path(name,'r',(unsigned)children[i]);
        if (transfer(name,OPEN_EXISTING,READ,&report,sizeof(report))!=(long)sizeof(report)) stop(93);
        dump((unsigned)children[i], &report);
    }
    stop(37);
}
#endif
