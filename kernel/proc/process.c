#include <proc/process.h>
#include <arch/riscv/trap.h>
#include <console/console.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <console/printk.h>
#include <lib/string.h>
#include <mm/vm.h>
#include <mm/page.h>
#include <lib/panic.h>
#include <platform/qemu_virt.h>

static u8 *user_span(struct user_task *t,const u8 *text,uptr addr,bool writing,usize *available) {
    uptr base=addr & ~(PAGE_SIZE-1UL);
    usize off=addr-base;
    *available=PAGE_SIZE-off;
    if (base==USER_STACK) return t->stack+off;
    if (base==USER_TEXT && !writing) return (u8 *)text+off;
    u8 *page=data_page(t,addr);
    if (!page) return NULL;
    t->leaf[(addr>>12)&511] |= PTE_A | (writing ? PTE_D : 0);
    usize left=t->data_size-(addr-USER_DATA_BASE);
    if (*available>left) *available=left;
    return page+off;
}
static bool copy_name(struct user_task *t,const u8 *text,uptr addr,char *out,usize cap) {
    for (usize i=0;i<cap;++i) {
        usize available;
        u8 *src=user_span(t,text,addr+i,false,&available);
        if (!src) return false;
        out[i]=*src;
        if (!out[i]) return i>0;
    }
    return false;
}
static i64 task_io(struct user_task *t,const u8 *text) {
    struct trap_frame *f=&t->ctx.regs;
    u64 call=f->x[17],fd=f->x[10];
    if (call==SYS_GETPID) return t->pid;
    if (call==SYS_LIST) return vfs_list(NULL);
    if (call==SYS_UNLINK) {
        char name[128];
        if (!copy_name(t,text,fd,name,sizeof(name))) return -K_EINVAL;
        return vfs_unlink(name);
    }
    if (call==SYS_MKDIR) {
        char name[128];
        if (!copy_name(t,text,fd,name,sizeof(name))) return -K_EINVAL;
        return vfs_mkdir(name);
    }
    if (call==SYS_LIST_PATH) {
        char name[128];
        if (!copy_name(t,text,fd,name,sizeof(name))) return -K_EINVAL;
        return vfs_list(name);
    }
    if (call==SYS_SEEK) {
        if (fd<3 || fd>=7 || !t->files[fd-3].node) return -K_EBADF;
        return file_seek(&t->files[fd-3], f->x[11]);
    }
    if (call==SYS_OPEN || call==SYS_OPEN_EXISTING) {
        char name[128];
        if (!copy_name(t,text,fd,name,sizeof(name))) return -K_EINVAL;
        for (unsigned i=0;i<4;++i) if (!t->files[i].node) {
            int rc=call==SYS_OPEN ? vfs_open(name,&t->files[i].node) : vfs_lookup(name,&t->files[i].node);
            t->files[i].offset=0;
            return rc ? rc : (int)i+3;
        }
        return -K_ENOSPC;
    }
    if (call!=SYS_WRITE && call!=SYS_READ && call!=SYS_CLOSE) return -K_ENOSYS;
    bool console=fd==1 && call==SYS_WRITE;
    struct file_handle *file=NULL;
    if (!console) {
        if (fd<3 || fd>=7 || !t->files[fd-3].node) return -K_EBADF;
        file=&t->files[fd-3];
        if (call==SYS_CLOSE) { *file=(struct file_handle){0}; return 0; }
    }
    usize done=0;
    while (done<f->x[12]) {
        usize n;
        u8 *ptr=user_span(t,text,f->x[11]+done,call==SYS_READ,&n);
        if (!ptr) return done ? (i64)done : -K_EINVAL;
        if (n>f->x[12]-done) n=f->x[12]-done;
        i64 rc=n;
        if (console) for (usize i=0;i<n;++i) console_putc(ptr[i]);
        else if (call==SYS_READ) rc=file_read(file,ptr,n);
        else rc=file_write(file,ptr,n);
        if (rc<0) return done ? (i64)done : rc;
        done+=rc;
        if ((usize)rc<n) break;
    }
    return done;
}
#define TASK_LIMIT 8
static struct user_task pool[TASK_LIMIT];
static u64 clock_time(void) {
    u64 tick; __asm__ volatile("rdtime %0" : "=r"(tick)); return tick;
}
static i64 spawn_disk(struct user_task *parent, const u8 *image, unsigned pid) {
    char name[100];
    if (!copy_name(parent,image,parent->ctx.regs.x[10],name,sizeof(name))) return -K_EINVAL;
    for (unsigned i = 0; i < TASK_LIMIT; ++i) {
        struct user_task *t = &pool[i];
        if (t->state != PROC_UNUSED) continue;
        *t = (struct user_task){.pid=pid, .parent=parent->pid,.slot=i};
        t->owned_text = page_alloc(); t->stack = page_alloc();
        int rc = -K_ENOMEM;
        if (t->owned_text && t->stack && prepare_task(t,t->owned_text))
            rc = disk_load_elf(name,t->owned_text,USER_TEXT,&t->ctx.regs.sepc,i,&t->data_size);
        if (rc) { release_task(t); return rc; }
        t->ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
        __asm__ volatile("fence.i" ::: "memory");
        t->state = PROC_READY;
        return pid;
    }
    return -K_ENOMEM;
}
static struct user_task *child_of(unsigned parent, u64 pid) {
    for (unsigned i=0; i<TASK_LIMIT; ++i)
        if (pool[i].state != PROC_UNUSED && pool[i].parent==parent && pool[i].pid==pid) return &pool[i];
    return NULL;
}
unsigned run_tasks(struct user_task *initial, usize count, const u8 *text) {
    unsigned live=count, ticks=0, next_pid=count+1;
    memset(pool,0,sizeof(pool));
    for (usize i=0; i<count; ++i) {
        pool[i]=initial[i];
        if (!prepare_task(&pool[i],text)) {
            release_task(&pool[i]); pool[i].state=PROC_ZOMBIE; pool[i].status=-K_ENOMEM; --live;
        }
    }
    __asm__ volatile("csrci sip,2; csrsi sie,2" ::: "memory");
    while (live) {
        bool ran=false;
        for (unsigned i=0; i<TASK_LIMIT; ++i) {
            struct user_task *t=&pool[i];
            struct trap_frame *f=&t->ctx.regs;
            if (t->state==PROC_BLOCKED && t->input_wait) {
                int ch=console_getc();
                if (ch>=0) { f->x[10]=ch; t->input_wait=false; t->state=PROC_READY; }
            } else if (t->state==PROC_BLOCKED && !t->waiting && clock_time()>=t->wake_time) t->state=PROC_READY;
            if (t->state!=PROC_READY) continue;
            const u8 *image=t->owned_text ? t->owned_text : text;
            ran=true; t->state=PROC_RUNNING;
            while (t->state==PROC_RUNNING) {
                select_table(t->table);
                user_step(&t->ctx);
                select_kernel_table();
                if (f->scause==((1UL<<63)|1)) {
                    __asm__ volatile("csrci sip,2" ::: "memory");
                    ++ticks; t->state=PROC_READY; break;
                }
                if ((f->scause==13 || f->scause==15) && handle_data_fault(t,f->stval)) continue;
                if (f->scause==8) {
                    f->sepc+=4;
                    switch (f->x[17]) {
                    case SYS_YIELD: f->x[10]=0; t->state=PROC_READY; continue;
                    case SYS_GETCHAR: t->input_wait=true; t->state=PROC_BLOCKED; continue;
                    case SYS_SLEEP:
                        if (f->x[10]>60000) { f->x[10]=-K_EINVAL; continue; }
                        t->wake_time=clock_time()+10000*f->x[10]; f->x[10]=0; t->state=PROC_BLOCKED; continue;
                    case SYS_SPAWN: {
                        i64 pid=spawn_disk(t,image,next_pid);
                        if (pid>0) { ++live; ++next_pid; }
                        f->x[10]=pid; continue;
                    }
                    case SYS_WAIT: {
                        struct user_task *child=child_of(t->pid,f->x[10]);
                        if (!child) f->x[10]=-K_EINVAL;
                        else if (child->state==PROC_ZOMBIE) { f->x[10]=child->status; child->state=PROC_UNUSED; }
                        else { t->waiting=child->pid; t->state=PROC_BLOCKED; }
                        continue;
                    }
                    case SYS_EXIT: t->status=(i64)f->x[10]; break;
                    default: f->x[10]=task_io(t,image); continue;
                    }
                } else t->status=-K_EINVAL;
                release_task(t); t->state=PROC_ZOMBIE; --live;
                for (unsigned j=0; j<TASK_LIMIT; ++j) {
                    struct user_task *p=&pool[j];
                    if (p->state==PROC_BLOCKED && p->pid==t->parent && p->waiting==t->pid) {
                        p->ctx.regs.x[10]=t->status; p->waiting=0; p->state=PROC_READY; t->state=PROC_UNUSED;
                    }
                    if (p->parent==t->pid) { p->parent=0; if (p->state==PROC_ZOMBIE) p->state=PROC_UNUSED; }
                }
                if (i>=count && !t->parent) t->state=PROC_UNUSED;
            }
        }
        if (!ran && live) __asm__ volatile("csrci sip,2; wfi" ::: "memory");
    }
    __asm__ volatile("csrci sie,2; csrci sip,2" ::: "memory");
    for (usize i=0;i<count;++i) initial[i]=pool[i];
    return ticks;
}

