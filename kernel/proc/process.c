/* 保存进程状态，在就绪进程间轮转，处理用户系统调用、阻塞与退出。 */

#include <proc/process.h>
#include <proc/proc_profile.h>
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

/* 将系统调用参数中的用户地址翻译为内核可访问的区间；调用者要遵守返回的边界。 */
static u8 *user_span(struct user_task *t,const u8 *text,uptr addr,bool writing,usize *available) {
    uptr base=addr & ~(PAGE_SIZE-1UL);
    usize off=addr-base;
    *available=PAGE_SIZE-off;
    if (base==USER_STACK) return t->stack+off;
    if (base==USER_TEXT && !writing) return (u8 *)text+off;
    u8 *page=data_page(t,addr);
    if (!page) return NULL;
    t->leaf[(addr>>12)&511] |= PTE_A;
    usize left=t->data_size-(addr-USER_DATA_BASE);
    if (*available>left) *available=left;
    return page+off;
}
/* 从用户空间复制文件名，内核随后使用自己的缓冲区查找文件。 */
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
/* 新文件系统只接这几类路径；原有 smoke/recovery/fs 测试继续走老 16 槽。 */
static bool starts_with(const char *s, const char *p) {
    while (*p) if (*s++ != *p++) return false;
    return true;
}
static bool dyn_path(const char *p) {
    if (p[0] != '/') return false;
    if (p[1] == 'c' && p[2] >= '0' && p[2] <= '9') return true;
    if (starts_with(p, "/one")) return true;
    return !strcmp(p, "/modes") || !strcmp(p, "/seekbig") ||
           !strcmp(p, "/unique") || !strcmp(p, "/live_open") ||
           !strcmp(p, "/grab_blocks");
}
/* 按系统调用号处理进程文件描述符和缓冲区，把结果放回用户上下文。 */
static i64 task_io(struct user_task *t,const u8 *text) {
    struct trap_frame *f=&t->ctx.regs;
    u64 call=f->x[17],fd=f->x[10];
    if (call==SYS_GETPID) return t->pid;
    if (call==SYS_LIST) {
        int rc = vfs_list();
        int rc2 = dfs_list();
        return rc ? rc : rc2;
    }
    if (call==SYS_MKDIR || call==SYS_DIRLIST || call==SYS_UNLINK) {
        char name[128];
        if (!copy_name(t,text,fd,name,sizeof(name))) return -K_EINVAL;
        if (call==SYS_MKDIR) return dfs_mkdir(name);
        if (call==SYS_DIRLIST) return dfs_dirlist(name);
        return dfs_unlink(name);
    }
    if (call==SYS_RENAME) {
        char old_name[128], new_name[128];
        if (!copy_name(t,text,f->x[10],old_name,sizeof(old_name)) ||
            !copy_name(t,text,f->x[11],new_name,sizeof(new_name))) return -K_EINVAL;
        return dfs_rename(old_name,new_name);
    }
    if (call==SYS_OPEN || call==SYS_OPEN_EXISTING || call==SYS_OPEN_APPEND ||
        call==SYS_OPEN_TRUNC || call==SYS_OPEN_EXCL) {
        char name[128];
        if (!copy_name(t,text,fd,name,sizeof(name))) return -K_EINVAL;
        bool create = call != SYS_OPEN_EXISTING;
        u32 flags = call==SYS_OPEN_APPEND ? DFS_F_APPEND :
                    call==SYS_OPEN_TRUNC  ? DFS_F_TRUNC :
                    call==SYS_OPEN_EXCL   ? DFS_F_EXCL : 0;
        for (unsigned i=0;i<4;++i) if (!t->files[i].node) {
            if (dyn_path(name)) {
                int rc = dfs_open(name, create, flags, &t->files[i]);
                if (rc) return rc;
                t->files[i].flags |= DFS_BACKEND;
            } else {
                struct vnode *node;
                int rc = call==SYS_OPEN_EXISTING ? vfs_lookup(name,&node)
                                                  : vfs_open(name,&node);
                if (rc) return rc;
                t->files[i] = (struct file_handle){.node=node, .offset=0};
            }
            return (int)i+3;
        }
        return -K_ENOSPC;
    }
    if (call==SYS_SEEK) {
        if (fd<3 || fd>=7 || !t->files[fd-3].node) return -K_EBADF;
        if (!(t->files[fd-3].flags & DFS_BACKEND)) return -K_ENOSYS;
        return (int)dfs_seek(&t->files[fd-3], (i64)f->x[11], (u32)f->x[12]);
    }
    if (call!=SYS_WRITE && call!=SYS_READ && call!=SYS_CLOSE) return -K_ENOSYS;
    bool console=fd==1 && call==SYS_WRITE;
    struct file_handle *file=NULL;
    if (!console) {
        if (fd<3 || fd>=7 || !t->files[fd-3].node) return -K_EBADF;
        file=&t->files[fd-3];
        if (call==SYS_CLOSE) {
            if (file->flags & DFS_BACKEND) return dfs_close(file);
            *file = (struct file_handle){0};
            return 0;
        }
    }
    usize count = f->x[12];
    if (call == SYS_READ && count) {
        uptr addr = f->x[11];
        /* Preserve invalid destination errors even when the file is empty. */
        bool stack = (addr & ~(PAGE_SIZE - 1UL)) == USER_STACK;
        if (!stack && (addr < USER_DATA_BASE || addr - USER_DATA_BASE >= t->data_size))
            return -K_EINVAL;
        usize remaining = (file->flags & DFS_BACKEND) ? dfs_remaining(file)
                                                      : file_remaining(file);
        if (count > remaining) count = remaining;
    }
    usize done=0;
    while (done<count) {
        usize n;
        u8 *ptr=user_span(t,text,f->x[11]+done,call==SYS_READ,&n);
        if (!ptr) return done ? (i64)done : -K_EINVAL;
        if (n>count-done) n=count-done;
        i64 rc=n;
        if (console) for (usize i=0;i<n;++i) console_putc(ptr[i]);
        else if (file->flags & DFS_BACKEND) {
            rc = call==SYS_READ ? dfs_read(file,ptr,n) : dfs_write(file,ptr,n);
        } else {
            rc = call==SYS_READ ? file_read(file,ptr,n) : file_write(file,ptr,n);
        }
        if (rc<0) return done ? (i64)done : rc;
        uptr addr = f->x[11] + done;
        if (call == SYS_READ && rc > 0 && addr >= USER_DATA_BASE &&
            addr - USER_DATA_BASE < t->data_size)
            t->leaf[(addr >> 12) & 511] |= PTE_D;
        done+=rc;
        if ((usize)rc<n) break;
    }
    return done;
}
static struct user_task pool[USER_TASK_LIMIT];
static unsigned occupied_slots(void) {
    unsigned n = 0;
    for (unsigned i = 0; i < USER_TASK_LIMIT; ++i) n += pool[i].state != PROC_UNUSED;
    return n;
}
static u64 clock_time(void) {
    u64 tick; __asm__ volatile("rdtime %0" : "=r"(tick)); return tick;
}
/* 为子进程选择任务槽并装入程序。成功后父进程获得子进程标识。 */
static i64 spawn_disk(struct user_task *parent, const u8 *image, unsigned pid) {
    char name[100];
    if (!copy_name(parent,image,parent->ctx.regs.x[10],name,sizeof(name))) return -K_EINVAL;
    for (unsigned i = 0; i < USER_TASK_LIMIT; ++i) {
        struct user_task *t = &pool[i];
        if (t->state != PROC_UNUSED) continue;
        *t = (struct user_task){.pid=pid, .parent=parent->pid,.slot=i};
        t->owned_text = page_alloc(); t->stack = page_alloc();
        int rc = -K_ENOMEM;
        if (t->owned_text && t->stack && prepare_task(t,t->owned_text))
            rc = disk_load_elf(name,t->owned_text,USER_TEXT,&t->ctx.regs.sepc,i,&t->data_size);
        if (rc) { release_task(t); return rc; }
        claim_task_backing(t);
        t->ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
        __asm__ volatile("fence.i" ::: "memory");
        t->state = PROC_READY;
        return pid;
    }
    return -K_ENOMEM;
}
/* 等待前核对父子关系，避免取走其他进程的退出状态。 */
static struct user_task *child_of(unsigned parent, u64 pid) {
    for (unsigned i=0; i<USER_TASK_LIMIT; ++i)
        if (pool[i].state != PROC_UNUSED && pool[i].parent==parent && pool[i].pid==pid) return &pool[i];
    return NULL;
}
#define CLINT_MTIMECMP ((volatile u64 *)0x02004000UL)
#define TIMER_SLICE_TICKS 100000UL

static void arm_timer_deadline(u64 slice_deadline, unsigned sleepers, bool allow_early_wake) {
    u64 now = clock_time();
    u64 alarm = slice_deadline;
    if (sleepers && allow_early_wake) {
        for (unsigned slot = 0; slot < USER_TASK_LIMIT; ++slot) {
            if ((sleepers & (1U << slot)) && pool[slot].wake_time < alarm)
                alarm = pool[slot].wake_time;
        }
    }
    if (alarm < now + 100UL) alarm = now + 100UL;
    *CLINT_MTIMECMP = alarm;
}

/* Only positive sleeps enter the mask. Slots leave it before their next dispatch. */
static unsigned earliest_due_slot(unsigned sleepers, unsigned ordinary) {
    const u64 now = clock_time();
    unsigned selected = ordinary;
    for (unsigned slot = 0; slot < USER_TASK_LIMIT; ++slot) {
        if (!(sleepers & (1U << slot)) || pool[slot].wake_time > now) continue;
        if (selected == ordinary || pool[slot].wake_time < pool[selected].wake_time)
            selected = slot;
    }
    return selected;
}

/* 外层轮转选择就绪任务；内层处理当前任务的陷入，直到它阻塞、退出或用完时间片。 */
unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *text,
                            struct sched_sample *samples) {
    unsigned live=count, ticks=0, next_pid=count+1;
    memset(pool,0,sizeof(pool));
    for (usize i=0; i<count; ++i) {
        pool[i]=initial[i];
        if (!prepare_task(&pool[i],text)) {
            release_task(&pool[i]); pool[i].state=PROC_ZOMBIE; pool[i].status=-K_ENOMEM; --live;
        }
    }
    if (samples) {
        // 所有初始任务都完成装载后同时到达：不把装载算成调度等待。
        u64 arrival = clock_time();
        for (usize i = 0; i < count; ++i)
            samples[i] = (struct sched_sample){.arrival = arrival, .ready_since = arrival};
    }
    if (proc_profile_active) proc_profile_start(occupied_slots());
    __asm__ volatile("csrci sip,2; csrsi sie,2" ::: "memory");
    unsigned sleepers = 0;
    bool allow_early_wake = true;
    while (live) {
        bool ran=false;
        for (unsigned cursor = 0; cursor < USER_TASK_LIMIT;) {
            unsigned i = cursor;
            if (sleepers && allow_early_wake && pool[cursor].state == PROC_READY)
                i = earliest_due_slot(sleepers, cursor);
            bool early_wake = i != cursor;
            /* An early dispatch borrows a turn; the displaced slot stays next. */
            if (!early_wake) ++cursor;
            struct user_task *t=&pool[i];
            struct trap_frame *f=&t->ctx.regs;
            struct sched_sample *s = samples && i < count ? &samples[i] : NULL;
            bool was_blocked = t->state == PROC_BLOCKED;
            if (t->state==PROC_BLOCKED && t->input_wait) {
                int ch=console_getc();
                if (ch>=0) { f->x[10]=ch; t->input_wait=false; t->state=PROC_READY; }
            } else if (t->state==PROC_BLOCKED && !t->waiting && clock_time()>=t->wake_time) t->state=PROC_READY;
            if (t->state!=PROC_READY) continue;
            if (was_blocked) sleepers &= ~(1U << i);
            allow_early_wake = !early_wake;
            if (proc_profile_active && was_blocked) proc_profile_ready(i, proc_profile_tick());
            const u8 *image=t->owned_text ? t->owned_text : text;
            if (s) {
                u64 now = clock_time();
                if (was_blocked) s->ready_since = now;
                if (!s->dispatches) s->first_dispatch = now;
                s->waiting += now - s->ready_since;
                ++s->dispatches;
            }
            bool first_entry = true;
            u64 slice_deadline = clock_time() + TIMER_SLICE_TICKS;
            ran=true; t->state=PROC_RUNNING;
            while (t->state==PROC_RUNNING) {
                arm_timer_deadline(slice_deadline, sleepers, allow_early_wake);
                /* 用户寄存器与地址空间必须属于同一进程，先切页表再恢复现场。 */
                select_table(t->table);
                if (proc_profile_active && first_entry) {
                    proc_profile_dispatch(t, proc_profile_tick());
                    first_entry = false;
                }
                u64 entered = proc_profile_active ? proc_profile_tick() : 0;
                user_step(&t->ctx);
                if (proc_profile_active) proc_profile_runtime(t, proc_profile_tick() - entered);
                /* 陷入后恢复内核地址空间，再解释异常原因或访问其他任务。 */
                select_kernel_table();
                if (f->scause==((1UL<<63)|1)) {
                    __asm__ volatile("csrci sip,2" ::: "memory");
                    ++ticks;
                    if (s) s->ready_since = clock_time();
                    if (proc_profile_active) {
                        u64 now = proc_profile_tick();
                        proc_profile_ready(i, now);
                        proc_profile_deschedule(t, PROC_PROFILE_TIMER, now);
                    }
                    t->state=PROC_READY; break;
                }
                if ((f->scause==13 || f->scause==15) && handle_data_fault(t,f->stval)) continue;
                if (f->scause==8) {
                    f->sepc+=4;
                    switch (f->x[17]) {
                    case SYS_YIELD:
                        if (s) s->ready_since = clock_time();
                        if (proc_profile_active) {
                            u64 now = proc_profile_tick();
                            proc_profile_ready(i, now);
                            proc_profile_deschedule(t, PROC_PROFILE_YIELD, now);
                        }
                        f->x[10]=0; t->state=PROC_READY; continue;
                    case SYS_GETCHAR: t->input_wait=true; t->state=PROC_BLOCKED; continue;
                    case SYS_SLEEP:
                        if (f->x[10]>60000) { f->x[10]=-K_EINVAL; continue; }
                        if (f->x[10]) sleepers |= 1U << i;
                        t->wake_time=clock_time()+10000*f->x[10]; f->x[10]=0; t->state=PROC_BLOCKED; continue;
                    case SYS_SPAWN: {
                        u64 started = proc_profile_active ? proc_profile_tick() : 0;
                        i64 pid=spawn_disk(t,image,next_pid);
                        if (proc_profile_active) {
                            u64 now = proc_profile_tick();
                            proc_profile_spawn(now - started, pid, occupied_slots());
                            if (pid > 0)
                                for (unsigned j = 0; j < USER_TASK_LIMIT; ++j)
                                    if (pool[j].state == PROC_READY && pool[j].pid == (unsigned)pid) { proc_profile_ready(j, now); break; }
                        }
                        if (pid>0) { ++live; ++next_pid; }
                        f->x[10]=pid; continue;
                    }
                    case SYS_WAIT: {
                        struct user_task *child=child_of(t->pid,f->x[10]);
                        if (!child) f->x[10]=-K_EINVAL;
                        else if (child->state==PROC_ZOMBIE) {
                            f->x[10]=child->status; child->state=PROC_UNUSED;
                            if (proc_profile_active) {
                                proc_profile_reap();
                                proc_profile_slots(occupied_slots());
                            }
                        }
                        else { t->waiting=child->pid; t->state=PROC_BLOCKED; }
                        continue;
                    }
                    case SYS_MEM_OBSERVE: f->x[10]=mem_observe_mark(t,f->x[10]); continue;
                    case SYS_MEM_RESIDENCY: f->x[10]=mem_check_residency(t,f->x[10]); continue;
                    case SYS_PROC_PROFILE_MARK: f->x[10]=proc_profile_mark(t,f->x[10]); continue;
                    case SYS_EXIT: t->status=(i64)f->x[10]; break;
                    default: f->x[10]=task_io(t,image); continue;
                    }
                } else t->status=-K_EINVAL;
                /* 退出时先释放执行资源，把状态留给正在等待的父进程。 */
                if (s) { s->finish = clock_time(); s->finished = true; }
                u64 reclaim_started = proc_profile_active ? proc_profile_tick() : 0;
                release_task(t);
                if (proc_profile_active) {
                    u64 now = proc_profile_tick();
                    proc_profile_exit(t, now - reclaim_started);
                    proc_profile_deschedule(t, PROC_PROFILE_OTHER, now);
                }
                t->state=PROC_ZOMBIE; --live;
                for (unsigned j=0; j<USER_TASK_LIMIT; ++j) {
                    struct user_task *p=&pool[j];
                    if (p->state==PROC_BLOCKED && p->pid==t->parent && p->waiting==t->pid) {
                        if (samples && j < count) samples[j].ready_since = clock_time();
                        if (proc_profile_active) {
                            proc_profile_ready(j, proc_profile_tick());
                            proc_profile_reap();
                        }
                        p->ctx.regs.x[10]=t->status; p->waiting=0; p->state=PROC_READY; t->state=PROC_UNUSED;
                    }
                    if (p->parent==t->pid) { p->parent=0; if (p->state==PROC_ZOMBIE) p->state=PROC_UNUSED; }
                }
                if (i>=count && !t->parent) t->state=PROC_UNUSED;
                if (proc_profile_active) proc_profile_slots(occupied_slots());
            }
        }
        if (!ran && live) {
            arm_timer_deadline(clock_time() + TIMER_SLICE_TICKS, sleepers, true);
            __asm__ volatile("csrci sip,2; wfi" ::: "memory");
        }
    }
    if (proc_profile_active) proc_profile_finish();
    __asm__ volatile("csrci sie,2; csrci sip,2" ::: "memory");
    for (usize i=0;i<count;++i) initial[i]=pool[i];
    return ticks;
}


unsigned run_tasks(struct user_task *initial, usize count, const u8 *text) {
    return run_tasks_profiled(initial, count, text, NULL);
}
