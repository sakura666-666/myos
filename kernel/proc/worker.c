/* One user-mode worker. Only hart 0 may mutate scheduler, VFS or VM state.
 * The handoff lock publishes the saved frame and page table in both directions. */
#include <proc/process.h>
#include <lib/spinlock.h>
#include <arch/riscv/csr.h>

static struct spinlock gate = SPINLOCK_INIT;
static struct user_task *job;
static bool online, finished, joining;
static u64 dispatched;

u64 worker_count(void) { return dispatched; }

void secondary_main(void) {
    trap_init();
    csr_write(sie, 2);
    for (;;) {
        __asm__ volatile("csrci sip,2" ::: "memory");
        u64 flags = spin_lock_irqsave(&gate);
        online = true;
        struct user_task *t = finished ? NULL : job;
        spin_unlock_irqrestore(&gate, flags);
        if (!t) { arch_wfi(); continue; }
        csr_write(satp, (8UL << 60) | ((uptr)t->table >> 12));
        __asm__ volatile("sfence.vma; fence.i" ::: "memory");
        user_step(&t->ctx);
        csr_write(satp, 0);
        __asm__ volatile("sfence.vma" ::: "memory");
        flags = spin_lock_irqsave(&gate);
        finished = true;
        if (joining) {
            __asm__ volatile("fence rw,ow" ::: "memory");
            *(volatile u32 *)0x02000000UL = 1;
        }
        spin_unlock_irqrestore(&gate, flags);
    }
}

bool worker_start(struct user_task *t) {
    u64 flags = spin_lock_irqsave(&gate);
    bool ready = online && !job;
    if (ready) {
        job = t;
        ++dispatched;
        __asm__ volatile("fence rw,ow" ::: "memory");
        *(volatile u32 *)0x02000004UL = 1;
    }
    spin_unlock_irqrestore(&gate, flags);
    return ready;
}

/* Never block the scheduling hart on an unfinished user quantum. */
bool worker_try_join(void) {
    u64 flags = spin_lock_irqsave(&gate);
    bool done = finished;
    joining = !done;
    if (done) { job = NULL; finished = false; }
    spin_unlock_irqrestore(&gate, flags);
    return done;
}
