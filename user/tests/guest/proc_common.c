/* Shared user-level process measurement: same ELFs on every kernel. */
typedef unsigned long word;
enum { EXIT=2,YIELD=3,SPAWN=8,WAIT=9,WRITE=1 };
enum { PASS=37,CHILDREN=7,WAVES=8,EPOCHS=3,YIELDS=128 };
#define MASK ((1UL<<31)-1)
static inline word tick(void) {
    word t; asm volatile("rdtime %0" : "=r"(t) :: "memory"); return t;
}
static inline long call(word nr,word arg) {
    register word a0 asm("a0")=arg; register word a7 asm("a7")=nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory"); return (long)a0;
}
static __attribute__((noreturn)) void finish(word n) { (void)call(EXIT,n); __builtin_unreachable(); }
#if PROC_COMMON == 0
struct dist { word min,total,max,n; };
struct life_result { struct dist spawn,wait; word ticks; };
struct parallel_result { word ticks,result[CHILDREN]; };
static void add(struct dist *d,word x) {
    if (!d->n || x<d->min) d->min=x;
    if (x>d->max) d->max=x;
    d->total+=x; ++d->n;
}
static long launch(const char *img) {
    long pid=call(SPAWN,(word)img); if (pid<=0) finish(101); return pid;
}
static word timed_child(long status) {
    if (status<=PASS || !((word)status>>31) || !((word)status&MASK)) finish(102);
    return (word)status;
}
static void life(unsigned count,struct life_result *out) {
    word start=tick();
    for (unsigned i=0;i<WAVES;++i) {
        long pids[CHILDREN];
        for (unsigned j=0;j<count;++j) {
            word a=tick(); pids[j]=launch("procmini.elf"); add(&out->spawn,tick()-a);
        }
        for (unsigned j=0;j<count;++j) {
            word a=tick(); long status=call(WAIT,(word)pids[j]); add(&out->wait,tick()-a);
            if (status!=PASS) finish(103);
        }
    }
    out->ticks=tick()-start;
}
static void parallel(const char *img,struct parallel_result *row) {
    long pids[CHILDREN]; word start=tick();
    for (unsigned j=0;j<CHILDREN;++j) pids[j]=launch(img);
    for (unsigned j=0;j<CHILDREN;++j) row->result[j]=timed_child(call(WAIT,(word)pids[j]));
    row->ticks=tick()-start;
}
static char *append(char *p,const char *s) { while (*s) *p++=*s++; return p; }
static char *field(char *p,const char *key,word x) {
    char rev[24]; unsigned n=0;
    *p++=' '; p=append(p,key); *p++='=';
    do { rev[n++]=(char)('0'+x%10); x/=10; } while (x);
    while (n) *p++=rev[--n];
    return p;
}
static void line(char *p,char *end) {
    *end++='\n';
    register word a0 asm("a0")=1,a1 asm("a1")=(word)p,a2 asm("a2")=(word)(end-p),a7 asm("a7")=WRITE;
    asm volatile("ecall" : "+r"(a0) : "r"(a1),"r"(a2),"r"(a7) : "memory");
    if (a0!=(word)(end-p)) finish(104);
}
static void show_life(unsigned n,const struct life_result *r) {
    char buf[260],*p=append(buf,"[proc-common-life]");
    p=field(p,"children",n); p=field(p,"done",r->spawn.n); p=field(p,"ticks",r->ticks);
    p=field(p,"spawn_min",r->spawn.min); p=field(p,"spawn_total",r->spawn.total); p=field(p,"spawn_max",r->spawn.max);
    p=field(p,"wait_min",r->wait.min); p=field(p,"wait_total",r->wait.total); p=field(p,"wait_max",r->wait.max);
    line(buf,p);
}
static void show_parallel(unsigned cpu,unsigned e,const struct parallel_result *r) {
    char buf[220],*p=append(buf,cpu?"[proc-common-cpu]":"[proc-common-yield]");
    if (cpu) p=field(p,"epoch",e);
    p=field(p,"children",CHILDREN); p=field(p,"done",CHILDREN);
    if (!cpu) p=field(p,"yields",CHILDREN*YIELDS);
    p=field(p,"ticks",r->ticks); line(buf,p);
    for (unsigned i=0;i<CHILDREN;++i) {
        p=append(buf,cpu?"[proc-common-child] mode=cpu":"[proc-common-child] mode=yield");
        p=field(p,"epoch",e); p=field(p,"worker",i+1);
        p=field(p,"ticks",r->result[i]>>31); p=field(p,"maxgap",r->result[i]&MASK); line(buf,p);
    }
}
void _start(void) {
    struct life_result result[3];
    volatile unsigned char *const zero=(volatile unsigned char *)result;
    for (unsigned i=0;i<sizeof(result);++i) zero[i]=0;
    for (unsigned i=0;i<3;++i) life((1U<<(i+1))-1,&result[i]);
    struct parallel_result yielded,cpu[EPOCHS];
    parallel("procyield.elf",&yielded);
    for (unsigned i=0;i<EPOCHS;++i) parallel("proccpu.elf",&cpu[i]);
    long pids[CHILDREN]; word start=tick();
    for (unsigned i=0;i<CHILDREN;++i) pids[i]=launch("proccpu.elf");
    for (unsigned i=0;i<4;++i) if (call(SPAWN,(word)"procmini.elf")!=-12) finish(105);
    for (unsigned i=0;i<CHILDREN;++i) (void)timed_child(call(WAIT,(word)pids[i]));
    word pressure=tick()-start;
    start=tick();
    for (unsigned i=0;i<2;++i) if (call(WAIT,(word)launch("procmini.elf"))!=PASS) finish(106);
    word recovery=tick()-start;
    for (unsigned i=0;i<3;++i) show_life((1U<<(i+1))-1,&result[i]);
    show_parallel(0,1,&yielded);
    for (unsigned i=0;i<EPOCHS;++i) show_parallel(1,i+1,&cpu[i]);
    char buf[200],*p=append(buf,"[proc-common-pressure]");
    p=field(p,"peak",8); p=field(p,"denied",4); p=field(p,"recovered",2);
    p=field(p,"ticks",pressure); p=field(p,"recovery_ticks",recovery); line(buf,p);
    line(buf,append(buf,"[proc-common] PASS")); finish(PASS);
}
#else
void _start(void) {
#if PROC_COMMON == 1
    finish(PASS);
#else
    word first=tick(),prev=first,high=0;
#if PROC_COMMON == 2
    for (unsigned i=0;i<YIELDS;++i) {
        word before=tick(); if (call(YIELD,0)) finish(107); prev=tick();
        word delta=prev-before; if (delta>high) high=delta;
    }
#elif PROC_COMMON == 3
    for (unsigned i=0;i<16;++i) {
        word loops=1000000;
        asm volatile("1: addi %0,%0,-1; bnez %0,1b" : "+r"(loops) :: "memory");
        word now=tick(),delta=now-prev; if (delta>high) high=delta; prev=now;
    }
#else
#error unknown workload
#endif
    word elapsed=prev-first;
    if (!elapsed || elapsed>MASK || !high || high>MASK) finish(108);
    finish((elapsed<<31)|high);
#endif
}
#endif
