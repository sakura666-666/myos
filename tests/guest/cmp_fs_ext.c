/* Common filesystem workload; no branch-private calls. */
typedef unsigned long word;
enum { SIZE=1024, FILES=8, N=512 };
static unsigned char data[SIZE] __attribute__((aligned(4096)));
static struct sample { word n,ticks,low,high; } mixed[4];
static const char names[FILES][7]={"/mx0","/mx1","/mx2","/mx3","/mx4","/mx5","/mx6","/mx7"};

static inline long call(word nr,word a,word b,word c) {
    register word a0 asm("a0")=a,a1 asm("a1")=b,a2 asm("a2")=c,a7 asm("a7")=nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a1),"r"(a2),"r"(a7) : "memory"); return (long)a0;
}
static inline word tick(void) {
    word t; asm volatile("rdtime %0" : "=r"(t) :: "memory"); return t;
}
static __attribute__((noreturn)) void done(word code) {
    call(2,code,0,0); __builtin_unreachable();
}
static char *cat(char *p,const char *s) { while (*s) *p++=*s++; return p; }
static char *num(char *p,word n) {
    char rev[24]; unsigned i=0;
    do { rev[i++]=(char)('0'+n%10); n/=10; } while (n);
    while (i) *p++=rev[--i];
    return p;
}
static void emit(const char *phase,const char *op,word n,word bytes,word ticks,word lo,word hi) {
    char line[232],*p=cat(line,op?"[cmpfs-ext-op] phase=":"[cmpfs-ext] phase=");
    p=cat(p,phase); if (op) p=cat(cat(p," op="),op);
    p=num(cat(p," n="),n); p=num(cat(p," bytes="),bytes); p=num(cat(p," ticks="),ticks);
    if (op) { p=num(cat(p," min="),lo); p=num(cat(p," max="),hi); }
    *p++='\n'; if (call(1,1,(word)line,p-line)!=p-line) done(49);
}
static void add(struct sample *s,word t) {
    if (!s->n || t<s->low) s->low=t;
    if (!s->n || t>s->high) s->high=t;
    ++s->n; s->ticks+=t;
}
static unsigned char pattern(unsigned f,unsigned v,unsigned i) {
    return (unsigned char)(f*43U+v*73U+i*23U+(i>>5));
}
static int verify(unsigned f,unsigned first,unsigned rest,unsigned count) {
    for (unsigned i=0;i<count;++i)
        if (data[i]!=pattern(f,i<64?first:rest,i)) return 0;
    return 1;
}
static void fill(unsigned f,unsigned v,unsigned n) {
    for (unsigned i=0;i<n;++i) data[i]=pattern(f,v,i);
}
static unsigned random_word(unsigned *p) {
    unsigned x=*p; x^=x<<13; x^=x>>17; x^=x<<5; return *p=x;
}
void _start(void) {
    unsigned first[FILES]={0},rest[FILES]={0};
    struct sample create={0},hit={0},miss={0};
    if (call(13,(word)"/noent",0,0)!=-2) done(40);
    for (unsigned i=0;i<FILES;++i) {
        if (call(13,(word)names[i],0,0)!=-2) done(41);
        word t=tick(); long fd=call(4,(word)names[i],0,0);
        add(&create,tick()-t);
        if (fd<3) done(42);
        fill(i,0,SIZE);
        if (call(1,fd,(word)data,SIZE)!=SIZE || call(6,fd,0,0)!=0) done(43);
    }
    unsigned seed=0x46e07f93U;
    for (unsigned i=0;i<N;++i) {
        unsigned f=random_word(&seed)&(FILES-1);
        word t=tick(); long fd=call(13,(word)names[f],0,0); add(&hit,tick()-t);
        if (fd<3 || call(6,fd,0,0)!=0) done(44);
        t=tick(); long rc=call(13,(word)"/noent",0,0); add(&miss,tick()-t);
        if (rc!=-2) done(45);
    }
    word start=tick();
    for (unsigned i=0;i<N;++i) {
        unsigned f=random_word(&seed)&(FILES-1),writing=(i&3U)==0,full=(i>>2)&1U;
        unsigned count=full?SIZE:64U,v=i+1;
        long fd=call(13,(word)names[f],0,0);
        if (fd<3) done(46);
        if (writing) fill(f,v,count);
        word t=tick(); long rc=call(writing?1:5,fd,(word)data,count);
        add(&mixed[2*writing+full],tick()-t);
        if (rc!=count || call(6,fd,0,0)!=0) done(47);
        if (writing) { first[f]=v; if (full) rest[f]=v; }
        else if (!verify(f,first[f],rest[f],count)) done(48);
    }
    word wall=tick()-start;
    for (unsigned f=0;f<FILES;++f) {
        long fd=call(13,(word)names[f],0,0);
        if (fd<3 || call(5,fd,(word)data,SIZE)!=SIZE ||
            !verify(f,first[f],rest[f],SIZE) || call(6,fd,0,0)!=0) done(50);
    }
    emit("create",0,create.n,0,create.ticks,0,0);
    emit("openhit",0,hit.n,0,hit.ticks,0,0);
    emit("openmiss",0,miss.n,0,miss.ticks,0,0);
    emit("mixed",0,N,256UL*(64+SIZE),wall,0,0);
    static const char *const ops[4]={"read64","read1024","write64","write1024"};
    for (unsigned i=0;i<4;++i) {
        const struct sample *s=&mixed[i];
        emit("mixed",ops[i],s->n,s->n*(i%2?SIZE:64),s->ticks,s->low,s->high);
    }
    static const char pass[]="[cmpfs-ext] PASS\n";
    if (call(1,1,(word)pass,sizeof(pass)-1)!=sizeof(pass)-1) done(51);
    done(37);
}
