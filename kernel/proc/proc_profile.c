#include <proc/proc_profile.h>
#include <proc/process.h>
#include <console/printk.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/page.h>
#include <mm/vm.h>

/* Bounded storage. Bins are [0], [1], [2,3], [4,7], ...; the last saturates. */
enum { BINS = 33, WINDOWS = 25, MARKS = 96, DETAILED_PIDS = 128, TOTAL_ID = 999 };
enum metric { M_READY, M_YIELD, M_TIMER, M_SPAWN, M_EXIT, M_COUNT };
struct latency { u64 n, min, max, sum; u64 bins[BINS]; };
struct window {
    u64 id, t0, t1;
    u64 yield, timer, yield_switch, timer_switch, spawn_ok, spawn_fail, exits;
    u64 reaped, spawn_enomem, slots_peak;
    struct latency lat[M_COUNT];
};
struct task_obs { u64 dispatch, runtime, ready; i64 status; bool done; };
bool proc_profile_active;
static struct {
    struct window total, part[WINDOWS];
    struct task_obs tasks[DETAILED_PIDS + 1];
    struct { u64 tag, tick; unsigned pid; } marks[MARKS];
    u64 since[USER_TASK_LIMIT], outgoing_tick;
    unsigned outgoing_pid, slots, nw, nm;
    enum proc_profile_reason outgoing_reason;
    bool invalid;
} profile;

u64 proc_profile_tick(void) {
    u64 tick;
    __asm__ volatile("rdtime %0" : "=r"(tick) :: "memory");
    return tick;
}

static struct window *current(void) { return &profile.part[profile.nw - 1]; }
#define BOTH_INC(member) do { ++profile.total.member; ++current()->member; } while (0)

static unsigned latency_bin(u64 value) {
    unsigned i = value != 0;
    while (value > 1 && i < BINS - 1) { value >>= 1; ++i; }
    return i;
}
static void add(struct latency *l, u64 delta, unsigned bin) {
    if (!l->n || delta < l->min) l->min = delta;
    if (!l->n || delta > l->max) l->max = delta;
    ++l->n;
    l->sum += delta;
    ++l->bins[bin];
}
static void observe(enum metric m, u64 delta) {
    unsigned bin = latency_bin(delta);
    add(&profile.total.lat[m], delta, bin);
    add(&current()->lat[m], delta, bin);
}
static void occupancy(unsigned n) {
    profile.slots = n;
    if (n > profile.total.slots_peak) profile.total.slots_peak = n;
    if (n > current()->slots_peak) current()->slots_peak = n;
}
void proc_profile_start(unsigned slots) {
    u64 tick = proc_profile_tick();
    profile.nw = 1;
    profile.total.id = TOTAL_ID;
    profile.total.t0 = current()->t0 = tick;
    occupancy(slots);
    for (unsigned s = 0; s != USER_TASK_LIMIT; ++s) profile.since[s] = tick;
}
void proc_profile_finish(void) { profile.total.t1 = current()->t1 = proc_profile_tick(); }
void proc_profile_ready(unsigned slot, u64 tick) { profile.since[slot] = tick; }
void proc_profile_dispatch(const struct user_task *t, u64 tick) {
    u64 wait = tick - profile.since[t->slot];
    observe(M_READY, wait);
    if (t->pid <= DETAILED_PIDS) {
        ++profile.tasks[t->pid].dispatch;
        profile.tasks[t->pid].ready += wait;
    }
    if (profile.outgoing_pid && profile.outgoing_pid != t->pid) {
        u64 gap = tick - profile.outgoing_tick;
        if (profile.outgoing_reason == PROC_PROFILE_YIELD) {
            BOTH_INC(yield_switch);
            observe(M_YIELD, gap);
        } else if (profile.outgoing_reason == PROC_PROFILE_TIMER) {
            BOTH_INC(timer_switch);
            observe(M_TIMER, gap);
        }
    }
    profile.outgoing_pid = 0;
}
void proc_profile_deschedule(const struct user_task *t, enum proc_profile_reason reason, u64 tick) {
    if (reason == PROC_PROFILE_YIELD) BOTH_INC(yield);
    else if (reason == PROC_PROFILE_TIMER) BOTH_INC(timer);
    profile.outgoing_pid = t->pid;
    profile.outgoing_reason = reason;
    profile.outgoing_tick = tick;
}
void proc_profile_runtime(const struct user_task *t, u64 elapsed) {
    if (t->pid <= DETAILED_PIDS) profile.tasks[t->pid].runtime += elapsed;
}
void proc_profile_spawn(u64 elapsed, i64 rc, unsigned slots) {
    if (rc > 0) {
        BOTH_INC(spawn_ok);
        observe(M_SPAWN, elapsed);
    } else {
        BOTH_INC(spawn_fail);
        if (rc == -K_ENOMEM) BOTH_INC(spawn_enomem);
    }
    occupancy(slots);
}
void proc_profile_reap(void) { BOTH_INC(reaped); }
void proc_profile_slots(unsigned slots) { occupancy(slots); }
void proc_profile_exit(const struct user_task *t, u64 elapsed) {
    BOTH_INC(exits);
    observe(M_EXIT, elapsed);
    if (t->pid <= DETAILED_PIDS) {
        profile.tasks[t->pid].status = t->status;
        profile.tasks[t->pid].done = true;
    }
}
i64 proc_profile_mark(const struct user_task *t, u64 tag) {
    if (!proc_profile_active) return -K_ENOSYS;
    u64 tick = proc_profile_tick();
    if (profile.nm == MARKS || (t->pid == 1 && (!tag || tag >= TOTAL_ID || profile.nw == WINDOWS))) {
        profile.invalid = true;
        return -K_EINVAL;
    }
    if (t->pid == 1) {
        for (unsigned i = 0; i < profile.nw; ++i)
            if (profile.part[i].id == tag) { profile.invalid = true; return -K_EINVAL; }
        current()->t1 = tick;
        ++profile.nw;
        current()->id = tag;
        current()->t0 = tick;
        current()->slots_peak = profile.slots;
    }
    profile.marks[profile.nm++] = (typeof(profile.marks[0])){tag, tick, t->pid};
    return 0;
}
static void print_window(const struct window *w) {
    static const char *const names[] = {"ready", "yield", "timer", "spawn", "exit"};
    printk("[procbench-window] id=%lu t0=%lu t1=%lu yield=%lu timer=%lu yield_switch=%lu timer_switch=%lu "
           "spawn_ok=%lu spawn_fail=%lu exits=%lu reaped=%lu spawn_enomem=%lu slots_peak=%lu\n",
           w->id, w->t0, w->t1, w->yield, w->timer, w->yield_switch, w->timer_switch,
           w->spawn_ok, w->spawn_fail, w->exits, w->reaped, w->spawn_enomem, w->slots_peak);
    for (unsigned i = 0; i != M_COUNT; ++i) {
        const struct latency *l = &w->lat[i];
        u64 lo = 0, hi = 0;
        if (l->n) {
            u64 rank = l->n - l->n / 100, covered = 0;
            for (unsigned b = 0; b != BINS; ++b) {
                covered += l->bins[b];
                if (covered < rank) continue;
                lo = b ? 1UL << (b - 1) : 0;
                hi = b == BINS - 1 ? l->max : (1UL << b) - 1;
                if (lo < l->min) lo = l->min;
                if (hi > l->max) hi = l->max;
                break;
            }
        }
        printk("[procbench-lat] id=%lu kind=%s n=%lu min=%lu max=%lu sum=%lu p99_lo=%lu p99_hi=%lu\n",
               w->id, names[i], l->n, l->min, l->max, l->sum, lo, hi);
    }
}
void user_proc_benchmark(const char *name) {
    memset(&profile, 0, sizeof(profile));
    usize before = page_free_count();
    proc_profile_active = true;
    i64 result = user_run_disk(name);
    proc_profile_active = false;
    usize after = page_free_count();
    for (unsigned i = 0; i < profile.nm; ++i)
        printk("[procbench-mark] tag=%lu pid=%u tick=%lu\n", profile.marks[i].tag,
               profile.marks[i].pid, profile.marks[i].tick);
    if (profile.nw) print_window(&profile.total);
    for (unsigned i = 0; i < profile.nw; ++i) print_window(&profile.part[i]);
    for (unsigned pid = 1; pid <= DETAILED_PIDS; ++pid) {
        const struct task_obs *task = &profile.tasks[pid];
        if (task->done)
            printk("[procbench-task] pid=%u dispatch=%lu runtime=%lu ready=%lu status=%ld\n",
                   pid, task->dispatch, task->runtime, task->ready, task->status);
    }
    if (profile.invalid) result = -K_EINVAL;
    printk("[procbench] result=%ld free_before=%lu free_after=%lu limit=%u\n",
           result, before, after, (unsigned)USER_TASK_LIMIT);
}
