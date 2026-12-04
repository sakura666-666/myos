#ifdef EASTOS_COMPARE_RAW
/* Identical QD=1 512 B probe on each branch; not a production driver. */
#include <drivers/block/compare_disk.h>
#include <compat/stubs.h>
#include <console/printk.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/vm.h>

enum { SECTOR=512, COUNT=2048, POOL=4096, WINDOW=1024, WINDOWS=8, BINS=33, RD=0, WR=1 };
_Static_assert(CMP_DISK_FIRST-1>=SWAP_SECTOR(8,0), "scratch must be after swap");
_Static_assert(CMP_DISK_COUNT==65536, "16-bit permutation range");
struct lat { u64 n,min,max,sum; u32 bins[BINS]; };
struct phase { u64 wall; struct lat op[2]; };
struct run { bool allowed; u64 checked,checksum,data[SECTOR/sizeof(u64)]; const char *stage; };
static struct phase windows[WINDOWS],total;
static u16 gens[POOL];

static u64 tick(void) {
    u64 t; __asm__ volatile("rdtime %0" : "=r"(t) :: "memory"); return t;
}
static int authorize(struct run *r) {
    static const u8 marker[SECTOR]="EASTOS-DISKBENCH-SCRATCH-V1";
    u64 capacity=0;
    if (compare_disk_capacity(&capacity) || capacity!=CMP_DISK_SECTORS ||
        data_read(CMP_DISK_FIRST-1,r->data) || memcmp(r->data,marker,sizeof(marker)))
        return -K_EINVAL;
    r->allowed=true;
    return 0;
}
static void sample(struct lat *l,u64 t) {
    unsigned b=t!=0;
    for (u64 v=t;v>1 && b<BINS-1;v>>=1) ++b;
    ++l->bins[b];
    if (!l->n || t<l->min) l->min=t;
    if (!l->n || t>l->max) l->max=t;
    ++l->n; l->sum+=t;
}
static void accumulate(struct phase *a,const struct phase *b) {
    a->wall+=b->wall;
    for (unsigned d=0;d<2;++d) {
        struct lat *x=&a->op[d];
        const struct lat *y=&b->op[d];
        if (!x->n || y->min<x->min) x->min=y->min;
        if (y->max>x->max) x->max=y->max;
        x->n+=y->n; x->sum+=y->sum;
        for (unsigned i=0;i<BINS;++i) x->bins[i]+=y->bins[i];
    }
}
static void tail(const struct lat *l,unsigned div,u64 *lo,u64 *hi) {
    u64 rank=l->n-l->n/div,seen=0;
    if (rank==l->n) { *lo=*hi=l->max; return; }
    for (unsigned b=0;b<BINS;++b) {
        seen+=l->bins[b];
        if (seen<rank) continue;
        u64 a=b?1UL<<(b-1):0, z=b==BINS-1?l->max:(1UL<<b)-1;
        *lo=a<l->min?l->min:a; *hi=z>l->max?l->max:z; return;
    }
    *lo=*hi=0;
}
static void emit(const char *name,const struct phase *p) {
    printk("[diskbench-phase] phase=%s ticks=%lu\n",name,p->wall);
    for (unsigned d=0;d<2;++d) {
        const struct lat *l=&p->op[d]; u64 lo,hi,x,y;
        tail(l,100,&lo,&hi); tail(l,1000,&x,&y);
        printk("[diskbench-op] phase=%s op=%s n=%lu bytes=%lu ticks=%lu min=%lu max=%lu sum=%lu "
               "p99_lo=%lu p99_hi=%lu p999_lo=%lu p999_hi=%lu\n",name,d==RD?"read":"write",
               l->n,l->n*SECTOR,l->sum,l->min,l->max,l->sum,lo,hi,x,y);
    }
}
static u64 value(u64 sector,unsigned generation,unsigned i) {
    return 0x9e3779b97f4a7c15UL*(1+((sector<<32)^((u64)generation<<16)^i));
}
static int op(struct run *r,unsigned d,u64 sector,unsigned generation,struct phase *p) {
    if (!r->allowed || sector<CMP_DISK_FIRST || sector>=CMP_DISK_SECTORS) {
        r->stage="range"; return -K_EINVAL;
    }
    if (d==WR) for (unsigned i=0;i<SECTOR/8;++i) r->data[i]=value(sector,generation,i);
    u64 start=p?tick():0;
    int rc=d==WR?block_write(sector,r->data):data_read(sector,r->data);
    if (p) sample(&p->op[d],tick()-start);
    if (rc) { r->stage=d==WR?"write":"read"; return rc; }
    if (d==RD) {
        for (unsigned i=0;i<SECTOR/8;++i) {
            if (r->data[i]!=value(sector,generation,i)) { r->stage="verify"; return -K_EINVAL; }
            r->checksum=(r->checksum^r->data[i])*0x100000001b3UL;
        }
        r->checked+=SECTOR;
    }
    return 0;
}
/* Reversible 16-bit mixing, so each selected target is distinct. */
static unsigned perm(unsigned v) {
    v^=v>>7; v=(v*40503U)&65535U; v^=v>>9; v=(v*47797U)&65535U; return v^(v>>5);
}
static int paired(struct run *r,bool random) {
    u64 before=tick();
    for (unsigned d=WR;;d=RD) {
        for (unsigned i=0;i<COUNT;++i) {
            int rc=op(r,d,CMP_DISK_FIRST+(random?perm(i^0x648fU):i),1,&total);
            if (rc) return rc;
        }
        if (d==RD) break;
    }
    total.wall=tick()-before;
    return 0;
}
static u64 mixsector(unsigned i) { return CMP_DISK_FIRST+perm(i^0xa913U); }
static int mixed(struct run *r) {
    for (unsigned i=0;i<POOL;++i) {
        int rc=op(r,WR,mixsector(i),0,NULL); if (rc) return rc;
    }
    memset(gens,0,sizeof(gens));
    u32 seed=0x8a1f34c3U;
    for (unsigned i=0;i<WINDOWS;++i) {
        struct phase *p=&windows[i];
        u64 before=tick();
        for (unsigned j=0;j<WINDOW;++j) {
            seed^=seed<<13; seed^=seed>>17; seed^=seed<<5;
            unsigned index=seed&(POOL-1),d=j%4==0?WR:RD;
            if (d==WR) ++gens[index];
            int rc=op(r,d,mixsector(index),gens[index],p); if (rc) return rc;
        }
        p->wall=tick()-before;
        accumulate(&total,p);
    }
    for (unsigned i=0;i<POOL;++i) if (gens[i]) {
        int rc=op(r,RD,mixsector(i),gens[i],NULL); if (rc) return rc;
    }
    return 0;
}
void compare_disk_benchmark(const char *mode) {
    bool seq=!strcmp(mode,"seq"),rand=!strcmp(mode,"rand"),mix=!strcmp(mode,"mix");
    if (!seq && !rand && !mix) {
        printk("[diskbench] FAIL case=invalid stage=argument code=%d\n",-K_EINVAL); return;
    }
    struct run r={.checksum=0xcbf29ce484222325UL,.stage="scratch"};
    int rc=authorize(&r);
    if (!rc) {
        memset(windows,0,sizeof(windows)); memset(&total,0,sizeof(total));
        rc=mix?mixed(&r):paired(&r,rand);
    }
    r.allowed=false;
    if (rc) { printk("[diskbench] FAIL case=%s stage=%s code=%d\n",mode,r.stage,rc); return; }
    if (mix) {
        char tag[]="mix01";
        for (unsigned i=0;i<WINDOWS;++i) { tag[4]='1'+i; emit(tag,&windows[i]); }
    }
    emit(mix?"mixall":mode,&total);
    printk("[diskbench-verify] bytes=%lu checksum=%lu\n",r.checked,r.checksum);
    printk("[diskbench] PASS case=%s qd=1 sector=%lu sectors=%lu\n",mode,CMP_DISK_FIRST,CMP_DISK_COUNT);
}
#endif
