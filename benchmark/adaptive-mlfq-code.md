# `perf/adaptive-mlfq` 候选策略完整代码留档（`4d9040d..2c230d5`）

本文件完整保留实验分支 `perf/adaptive-mlfq`（提交 `6dfd830`、`6543518`、`5742f16`、`2c230d5`，基于 `try1@4d9040d`）的核心内核实现与随机种子复测脚本文本。

> **保留目的**：经 **[`benchmark/README.md`](README.md)** 中的三版本横向基准与三组固定随机种子（75 次 QEMU 实测）验证，两项候选策略（`ADAPTIVE=1` 自适应成组换入、`MLFQ=1` 三层反馈队列）均未产生净收益，且 `MLFQ=1` 导致后台最长等待恶化 47.8%–96.5%、`membmix` 回归通过率降至 2/5（组合 1/5）。为保持 `try1` 主内核简洁与 100% 回归稳定，**上述代码未合入主线内核源码**，而以纯文档文本形式归档于本目录，供答辩审查与完整复现查证。

---

## 一、提交清单与编译开关

| 提交 SHA | 内容说明 |
| --- | --- |
| `6dfd830` | `bench: standardize phase, wake, filesystem and block measurements`（新增 `policy_bench.py` 与最慢等待/缺页耗时观测） |
| `6543518` | `mm: adapt single-page and group swap-ins using observed neighbor accesses`（可选 `ADAPTIVE=1` 自适应成组换入） |
| `5742f16` | `sched: implement optional three-level MLFQ and verify policy tradeoffs`（可选 `MLFQ=1` 三层反馈队列与 `mlfq_check` 单测） |
| `2c230d5` | `test: document and reproduce seeded paging and scheduler benchmarks`（新增 `random_retest.py` 固定随机种子 75 次对照与 `README-policy.md`） |

### `Makefile` 编译开关改动（diff）

```diff
diff --git a/Makefile b/Makefile
index 24e0bb2..322b660 100644
--- a/Makefile
+++ b/Makefile
@@ -5,7 +5,12 @@ KERNEL_LINKER_SCRIPT := $(KERNEL_DIR)/arch/riscv/kernel.ld
 .DEFAULT_GOAL := all
 .DELETE_ON_ERROR:
 SHELL := /bin/sh
-BUILD := build
+ADAPTIVE ?= 0
+MLFQ ?= 0
+ifneq ($(filter-out 0 1,$(ADAPTIVE) $(MLFQ)),)
+$(error ADAPTIVE and MLFQ must be 0 or 1)
+endif
+BUILD := $(if $(filter 1,$(ADAPTIVE)),build-adaptive,build)$(if $(filter 1,$(MLFQ)),-mlfq)
 TOOLPREFIX ?= $(shell for p in riscv64-unknown-elf- riscv64-linux-gnu- riscv64-unknown-linux-gnu-; do \
 if command -v $${p}gcc >/dev/null 2>&1; then printf '%s' $$p; break; fi; done)
 KCC := $(TOOLPREFIX)gcc
@@ -21,7 +26,7 @@ ARCH_FLAGS := -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax
 COMMON_FLAGS := $(ARCH_FLAGS) -ffreestanding -fno-builtin -fno-stack-protector \
 -fno-pie -fno-pic -fno-omit-frame-pointer -fno-common -msmall-data-limit=0 \
 -ffunction-sections -fdata-sections -I$(KERNEL_DIR)/include -g3 -O2 -MMD -MP
-CFLAGS := $(COMMON_FLAGS) -std=gnu11 -Wall -Wextra -Werror
+CFLAGS := -DEASTOS_MLFQ=$(MLFQ) -DEASTOS_ADAPTIVE=$(ADAPTIVE) $(COMMON_FLAGS) -std=gnu11 -Wall -Wextra -Werror

 # 横向对比裸盘探针仅在独立目录 build-compare 中启用。
 COMPARE_RAW ?= 0
```

---

## 二、自适应成组换入（`ADAPTIVE=1`）内核改动

通过每进程 `group_start` / `group_hits` / `sequential_gate` / `assessing_group` 四个字段记录上一组预读邻页的 `PTE_A` 硬件访问位；若连续接续且至少 8 个邻页被访问，允许下次阈值降为 1，否则惩罚性地把连续缺页阈值拉高到 `24` 页。

### 2.1 `kernel/include/proc/process.h`（diff）

```diff
diff --git a/kernel/include/proc/process.h b/kernel/include/proc/process.h
index 558b132..0002ce9 100644
--- a/kernel/include/proc/process.h
+++ b/kernel/include/proc/process.h
@@ -24,6 +24,8 @@ struct user_task {
     u64 *table, *middle, *leaf;
     usize data_size;
     unsigned slot, hand;
+    unsigned group_start, group_hits, sequential_gate;
+    bool assessing_group;
     unsigned last_fault_page, sequential_faults;
     struct { u8 *frame; unsigned page; bool speculative; } resident[USER_RESIDENT_PAGES];
     struct mem_observation {
```

### 2.2 `kernel/mm/vm.c`（diff）

```diff
diff --git a/kernel/mm/vm.c b/kernel/mm/vm.c
index 4832372..207005d 100644
--- a/kernel/mm/vm.c
+++ b/kernel/mm/vm.c
@@ -146,7 +146,7 @@ static struct {
     unsigned count;
     struct {
         struct mem_observation value;
-        u64 tick, tag;
+        u64 tick, tag, evicted;
         unsigned pid;
         bool exit;
     } events[MEM_OBSERVE_EVENTS];
@@ -195,6 +195,7 @@ static void mem_observe_scan(struct user_task *t, bool leaving) {

 static i64 mem_observe_record(struct user_task *t, u64 tag, bool exit) {
     u64 tick = mem_bench_tick();
+    u64 evicted = t->observation.wasted;
     mem_observe_scan(t, exit);
     if (mem_observe.count == MEM_OBSERVE_EVENTS) {
         mem_observe.overflow = true;
@@ -202,6 +203,7 @@ static i64 mem_observe_record(struct user_task *t, u64 tag, bool exit) {
     }
     unsigned i = mem_observe.count++;
     mem_observe.events[i].value = t->observation;
+    mem_observe.events[i].evicted = evicted;
     mem_observe.events[i].tick = tick;
     mem_observe.events[i].tag = tag;
     mem_observe.events[i].pid = t->pid;
@@ -331,25 +333,69 @@ static void mem_profile_resident(const struct user_task *t) {
     }
 }

+/* Readahead feedback belongs to the process. Record A before Clock clears it;
+   an observation command never consumes or resets policy feedback. */
+static void remember_group_access(struct user_task *t, unsigned page, u64 pte) {
+    unsigned offset = page - t->group_start;
+    if (t->assessing_group && offset && offset < GROUP_PAGES && (pte & PTE_A))
+        t->group_hits |= 1U << offset;
+}
+
+static bool adaptive_stream(struct user_task *t, unsigned page, bool adjacent) {
+    if (!t->assessing_group) return adjacent;
+    unsigned first = (USER_DATA_BASE >> 12) & 511;
+    unsigned hits = 0;
+    for (unsigned j = 1; j < GROUP_PAGES; ++j) {
+        unsigned neighbor = t->group_start + j;
+        remember_group_access(t, neighbor, t->leaf[first + neighbor]);
+        if (t->group_hits & (1U << j)) ++hits;
+    }
+    bool continuation = page == t->group_start + GROUP_PAGES;
+    t->assessing_group = false;
+    /* After a mostly wasted batch require a longer run before trying again. */
+    t->sequential_gate = continuation && hits >= GROUP_PAGES / 2 ? 1 : 24;
+    return continuation || adjacent;
+}
+
 static bool resolve_data_fault(struct user_task *t, uptr addr) {
     ++stats.faults;
     if (addr < USER_DATA_BASE || addr - USER_DATA_BASE >= t->data_size) return false;
     unsigned page = (addr - USER_DATA_BASE) / PAGE_SIZE;
     if (mem_observe.active) ++t->observation.faults;
     bool sequential = t->sequential_faults && page == t->last_fault_page + 1;
-    bool group_candidate = sequential && t->sequential_faults >= SEQUENTIAL_THRESHOLD &&
+    unsigned threshold = SEQUENTIAL_THRESHOLD;
+    if (EASTOS_ADAPTIVE && !mem_observe.single_page_only) {
+        sequential = adaptive_stream(t, page, sequential);
+        if (t->sequential_gate) threshold = t->sequential_gate;
+    }
+    bool group_candidate = sequential && t->sequential_faults >= threshold &&
                            page % GROUP_PAGES == 0 &&
                            (page + GROUP_PAGES) * PAGE_SIZE <= t->data_size;
     t->sequential_faults = sequential ? t->sequential_faults + 1 : 1;
     t->last_fault_page = page;
     if (group_candidate && !mem_observe.single_page_only) {
-        if (read_page_group(t, page)) return true;
+        if (read_page_group(t, page)) {
+            if (EASTOS_ADAPTIVE) {
+                t->group_start = page;
+                t->group_hits = 0;
+                t->assessing_group = true;
+            }
+            return true;
+        }
         ++stats.group_fallbacks;
     }
     return data_page(t, addr) != NULL;
 }

+static u64 observed_fault_ticks;
+
 bool handle_data_fault(struct user_task *t, uptr addr) {
+    if (mem_observe.active) {
+        u64 begin = mem_bench_tick();
+        bool ok = resolve_data_fault(t, addr);
+        observed_fault_ticks += mem_bench_tick() - begin;
+        return ok;
+    }
     if (!mem_profile.active) return resolve_data_fault(t, addr);
     unsigned requests = stats.swap_requests;
     mem_profile.handling_fault = true;
@@ -383,6 +429,7 @@ u8 *data_page(struct user_task *t,uptr addr) {
             unsigned old=t->resident[i].page;
             u64 *victim=&t->leaf[first+old];
             /* A 位记录近期访问。第一次扫到时清位，再给它一次留在内存中的机会。 */
+            if (EASTOS_ADAPTIVE) remember_group_access(t, old, *victim);
             if (mem_observe.active && (*victim & PTE_A))
                 mem_observe_access(t, i, *victim, false);
             if (*victim&PTE_A) { *victim &= ~PTE_A; continue; }
@@ -514,16 +561,20 @@ void user_mem_observe(const char *name, bool single_page_only) {
     mem_observe.overflow = false;
     mem_observe.single_page_only = single_page_only;
     mem_observe.active = true;
+    observed_fault_ticks = 0;
+    u64 begin = mem_bench_tick();
     i64 status = user_run_disk(name);
+    u64 elapsed = mem_bench_tick() - begin;
     mem_observe.active = false;
     mem_observe.single_page_only = false;
     for (unsigned i = 0; i < mem_observe.count; ++i) {
         const struct mem_observation *v = &mem_observe.events[i].value;
         unsigned pid = mem_observe.events[i].pid;
-        if (mem_observe.events[i].exit)
+        if (mem_observe.events[i].exit) {
+            printk("[policy-memory] req=%lu bytes=%lu faults=%lu evicted=%lu\n", v->read_req, v->read_bytes, v->faults, mem_observe.events[i].evicted);
             printk("[memobserve-exit] pid=%u prefetched=%lu useful=%lu wasted=%lu\n",
                    pid, v->prefetched, v->useful, v->wasted);
-        else
+        } else
             printk("[memobserve] tag=%lu pid=%u tick=%lu faults=%lu read_req=%lu read_bytes=%lu "
                    "prefetched=%lu useful=%lu wasted=%lu groups=%lu already_mapped=%lu "
                    "insufficient_slots=%lu block_unavailable=%lu\n", mem_observe.events[i].tag, pid,
@@ -535,6 +586,7 @@ void user_mem_observe(const char *name, bool single_page_only) {
         printk("[memobserve] FAIL: snapshot buffer overflow\n");
         status = -K_ENOSPC;
     }
+    printk("[policy-clock] elapsed=%lu fault_ticks=%lu\n", elapsed, observed_fault_ticks);
     printk("[memobserve] result=%ld\n", status);
 }
```

---

## 三、三层多级反馈队列（`MLFQ=1`）内核实现

实现三层定界 FIFO 就绪队列：时间片 `10 / 20 / 40 ms`，前两层降级累计配额 `10 / 40 ms`，主动让出/阻塞保留已用配额防时间片作弊，每 `200 ms` 周期 boost 到顶层并让旧低层任务优先获得新一轮派发机会。

### 3.1 `kernel/include/proc/mlfq.h`（完整源码）

```c
/* Bounded three-level FIFO queues for EastOS's single hart. The caller owns
 * process state; queue entries exist only between readiness and dispatch. */
#pragma once

enum { MLFQ_LEVELS = 3 };
struct feedback {
    unsigned level, owner;
    unsigned long long used;
    int queued;
};
struct feedback_queues {
    struct feedback task[USER_TASK_LIMIT];
    unsigned fifo[MLFQ_LEVELS][USER_TASK_LIMIT], count[MLFQ_LEVELS];
    unsigned long long boost_at;
    unsigned demotions, boosts, yield_demotions;
};

static inline void feedback_push(struct feedback_queues *q, unsigned slot) {
    struct feedback *f = &q->task[slot];
    if (f->queued) return;
    q->fifo[f->level][q->count[f->level]++] = slot;
    f->queued = 1;
}

static inline unsigned feedback_pop(struct feedback_queues *q) {
    for (unsigned l = 0; l < MLFQ_LEVELS; ++l) {
        if (!q->count[l]) continue;
        unsigned slot = q->fifo[l][0];
        --q->count[l];
        for (unsigned j = 0; j < q->count[l]; ++j)
            q->fifo[l][j] = q->fifo[l][j + 1];
        q->task[slot].queued = 0;
        return slot;
    }
    return USER_TASK_LIMIT;
}

static inline unsigned long long feedback_quantum(unsigned level) {
    return TIMER_SLICE_TICKS << level;
}
static inline unsigned long long feedback_budget(unsigned level) {
    return level ? 4ULL * TIMER_SLICE_TICKS : TIMER_SLICE_TICKS;
}
static inline void feedback_charge(struct feedback_queues *q, unsigned slot, unsigned long long ticks) {
    struct feedback *f = &q->task[slot];
    if (f->level == MLFQ_LEVELS - 1) return;
    f->used += ticks;
    while (f->level < MLFQ_LEVELS - 1 && f->used >= feedback_budget(f->level)) {
        f->used -= feedback_budget(f->level);
        ++f->level;
        ++q->demotions;
    }
}

static inline void feedback_boost(struct feedback_queues *q, unsigned long long now) {
    if (now < q->boost_at) return;
    /* Preserve arrival order within each old queue. The oldest low-priority
       work gets the first turns in this boost epoch. */
    unsigned order[USER_TASK_LIMIT], n = 0;
    for (unsigned l = MLFQ_LEVELS; l-- > 0;) {
        for (unsigned j = 0; j < q->count[l]; ++j)
            order[n++] = q->fifo[l][j];
        q->count[l] = 0;
    }
    for (unsigned i = 0; i < USER_TASK_LIMIT; ++i) {
        q->task[i].level = 0;
        q->task[i].used = 0;
        q->task[i].queued = 0;
    }
    for (unsigned i = 0; i < n; ++i) feedback_push(q, order[i]);
    q->boost_at = now + 20ULL * TIMER_SLICE_TICKS;
    ++q->boosts;
}
```

### 3.2 `kernel/proc/process.c`（diff）

```diff
diff --git a/kernel/proc/process.c b/kernel/proc/process.c
index a95f9e9..f15804e 100644
--- a/kernel/proc/process.c
+++ b/kernel/proc/process.c
@@ -156,6 +156,43 @@ static unsigned earliest_due_slot(unsigned sleepers, unsigned ordinary) {
     return selected;
 }

+#include <proc/mlfq.h>
+static struct feedback_queues feedback;
+
+/* Refresh blocked tasks even when higher-priority work is runnable. Enqueue
+   a displaced runner after all contemporaneous arrivals. */
+static unsigned feedback_next(unsigned *sleepers, unsigned previous,
+                              struct sched_sample *samples, usize count) {
+    u64 now = clock_time();
+    for (unsigned i = 0; i < USER_TASK_LIMIT; ++i) {
+        struct user_task *t = &pool[i];
+        if (t->state == PROC_BLOCKED && !t->waiting) {
+            u64 ready = now;
+            if (t->input_wait) {
+                int ch = console_getc();
+                if (ch < 0) continue;
+                t->ctx.regs.x[10] = ch;
+                t->input_wait = false;
+            } else {
+                if (now < t->wake_time) continue;
+                if (*sleepers & (1U << i)) ready = t->wake_time;
+            }
+            t->state = PROC_READY;
+            *sleepers &= ~(1U << i);
+            if (samples && i < count) samples[i].ready_since = ready;
+            if (proc_profile_active) proc_profile_ready(i, ready);
+        }
+        if (t->state != PROC_READY) continue;
+        if (feedback.task[i].owner != t->pid)
+            feedback.task[i] = (struct feedback){.owner=t->pid};
+        if (i != previous) feedback_push(&feedback, i);
+    }
+    if (previous < USER_TASK_LIMIT && pool[previous].state == PROC_READY)
+        feedback_push(&feedback, previous);
+    feedback_boost(&feedback, now);
+    return feedback_pop(&feedback);
+}
+
 /* 外层轮转选择就绪任务；内层处理当前任务的陷入，直到它阻塞、退出或用完时间片。 */
 unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *text,
                             struct sched_sample *samples) {
@@ -177,13 +214,22 @@ unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *te
     __asm__ volatile("csrci sip,2; csrsi sie,2" ::: "memory");
     unsigned sleepers = 0;
     bool allow_early_wake = true;
+    unsigned previous = USER_TASK_LIMIT;
+    if (EASTOS_MLFQ) {
+        memset(&feedback, 0, sizeof(feedback));
+        feedback.boost_at = clock_time() + 20ULL * TIMER_SLICE_TICKS;
+    }
     while (live) {
         bool ran=false;
         for (unsigned cursor = 0; cursor < USER_TASK_LIMIT;) {
             unsigned i = cursor;
-            if (sleepers && allow_early_wake && pool[cursor].state == PROC_READY)
+            if (EASTOS_MLFQ) {
+                i = feedback_next(&sleepers, previous, samples, count);
+                if (i == USER_TASK_LIMIT) break;
+                previous = i;
+            } else if (sleepers && allow_early_wake && pool[cursor].state == PROC_READY)
                 i = earliest_due_slot(sleepers, cursor);
-            bool early_wake = i != cursor;
+            bool early_wake = !EASTOS_MLFQ && i != cursor;
             /* An early dispatch borrows a turn; the displaced slot stays next. */
             if (!early_wake) ++cursor;
             struct user_task *t=&pool[i];
@@ -195,9 +241,10 @@ unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *te
                 if (ch>=0) { f->x[10]=ch; t->input_wait=false; t->state=PROC_READY; }
             } else if (t->state==PROC_BLOCKED && !t->waiting && clock_time()>=t->wake_time) t->state=PROC_READY;
             if (t->state!=PROC_READY) continue;
+            bool timer_wakeup = was_blocked && (sleepers & (1U << i));
             if (was_blocked) sleepers &= ~(1U << i);
             allow_early_wake = !early_wake;
-            if (proc_profile_active && was_blocked) proc_profile_ready(i, proc_profile_tick());
+            if (proc_profile_active && was_blocked) proc_profile_ready(i, timer_wakeup ? t->wake_time : proc_profile_tick());
             const u8 *image=t->owned_text ? t->owned_text : text;
             if (s) {
                 u64 now = clock_time();
@@ -207,7 +254,16 @@ unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *te
                 ++s->dispatches;
             }
             bool first_entry = true;
-            u64 slice_deadline = clock_time() + TIMER_SLICE_TICKS;
+            u64 quantum = TIMER_SLICE_TICKS;
+            if (EASTOS_MLFQ) {
+                struct feedback *f = &feedback.task[i];
+                quantum = feedback_quantum(f->level);
+                if (f->level < MLFQ_LEVELS - 1 && quantum > feedback_budget(f->level) - f->used)
+                    quantum = feedback_budget(f->level) - f->used;
+            }
+            u64 slice_deadline = clock_time() + quantum;
+            if (EASTOS_MLFQ && slice_deadline > feedback.boost_at) slice_deadline = feedback.boost_at;
+            u64 user_ticks = 0;
             ran=true; t->state=PROC_RUNNING;
             while (t->state==PROC_RUNNING) {
                 arm_timer_deadline(slice_deadline, sleepers, allow_early_wake);
@@ -217,9 +273,13 @@ unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *te
                     proc_profile_dispatch(t, proc_profile_tick());
                     first_entry = false;
                 }
-                u64 entered = proc_profile_active ? proc_profile_tick() : 0;
+                u64 entered = (EASTOS_MLFQ || proc_profile_active) ? proc_profile_tick() : 0;
                 user_step(&t->ctx);
-                if (proc_profile_active) proc_profile_runtime(t, proc_profile_tick() - entered);
+                if (EASTOS_MLFQ || proc_profile_active) {
+                    u64 elapsed = proc_profile_tick() - entered;
+                    user_ticks += elapsed;
+                    if (proc_profile_active) proc_profile_runtime(t, elapsed);
+                }
                 /* 陷入后恢复内核地址空间，再解释异常原因或访问其他任务。 */
                 select_kernel_table();
                 if (f->scause==((1UL<<63)|1)) {
@@ -308,12 +368,20 @@ unsigned run_tasks_profiled(struct user_task *initial, usize count, const u8 *te
                 if (i>=count && !t->parent) t->state=PROC_UNUSED;
                 if (proc_profile_active) proc_profile_slots(occupied_slots());
             }
+            if (EASTOS_MLFQ) {
+                unsigned level = feedback.task[i].level;
+                feedback_charge(&feedback, i, user_ticks);
+                if (feedback.task[i].level > level && f->scause == 8 && f->x[17] == SYS_YIELD)
+                    ++feedback.yield_demotions;
+            }
         }
         if (!ran && live) {
             arm_timer_deadline(clock_time() + TIMER_SLICE_TICKS, sleepers, true);
             __asm__ volatile("csrci sip,2; wfi" ::: "memory");
         }
     }
+    if (EASTOS_MLFQ && proc_profile_active)
+        printk("[mlfq] demotions=%u boosts=%u yield_demotions=%u\n", feedback.demotions, feedback.boosts, feedback.yield_demotions);
     if (proc_profile_active) proc_profile_finish();
     __asm__ volatile("csrci sie,2; csrci sip,2" ::: "memory");
     for (usize i=0;i<count;++i) initial[i]=pool[i];
```

### 3.3 `kernel/proc/proc_profile.c`（最长单次等待探针 diff）

```diff
diff --git a/kernel/proc/proc_profile.c b/kernel/proc/proc_profile.c
index 3cfb235..54fc479 100644
--- a/kernel/proc/proc_profile.c
+++ b/kernel/proc/proc_profile.c
@@ -16,7 +16,7 @@ struct window {
     u64 reaped, spawn_enomem, slots_peak;
     struct latency lat[M_COUNT];
 };
-struct task_obs { u64 dispatch, runtime, ready; i64 status; bool done; };
+struct task_obs { u64 dispatch, runtime, ready, longest_wait; i64 status; bool done; };
 bool proc_profile_active;
 static struct {
     struct window total, part[WINDOWS];
@@ -73,6 +73,7 @@ void proc_profile_dispatch(const struct user_task *t, u64 tick) {
     u64 wait = tick - profile.since[t->slot];
     observe(M_READY, wait);
     if (t->pid <= DETAILED_PIDS) {
+        if (wait > profile.tasks[t->pid].longest_wait) profile.tasks[t->pid].longest_wait = wait;
         ++profile.tasks[t->pid].dispatch;
         profile.tasks[t->pid].ready += wait;
     }
@@ -176,6 +177,8 @@ void user_proc_benchmark(const char *name) {
     for (unsigned i = 0; i < profile.nw; ++i) print_window(&profile.part[i]);
     for (unsigned pid = 1; pid <= DETAILED_PIDS; ++pid) {
         const struct task_obs *task = &profile.tasks[pid];
+        if (task->done)
+            printk("[policy-wait] pid=%u max=%lu\n", pid, task->longest_wait);
         if (task->done)
             printk("[procbench-task] pid=%u dispatch=%lu runtime=%lu ready=%lu status=%ld\n",
                    pid, task->dispatch, task->runtime, task->ready, task->status);
```

---

## 四、MLFQ 确定性队列单测与用户态防作弊来宾

### 4.1 `tests/host/mlfq_check.c`（宿主机确定性队列单测）

```c
/* Deterministic dispatch transitions using the exact queue code linked into the kernel. */
#include <assert.h>
#define USER_TASK_LIMIT 8
#define TIMER_SLICE_TICKS 100000ULL
#include <proc/mlfq.h>
int main(void) {
    struct feedback_queues q = {0};
    feedback_push(&q, 0);
    feedback_push(&q, 1);
    feedback_push(&q, 1);
    assert(feedback_pop(&q) == 0);
    for (int i = 0; i < 4; ++i) {
        feedback_charge(&q, 0, TIMER_SLICE_TICKS / 4);
        feedback_push(&q, 0); /* yield or later wake from blocking */
        if (!i) assert(feedback_pop(&q) == 1);
        assert(feedback_pop(&q) == 0);
    }
    assert(q.task[0].level == 1 && q.task[0].used == 0);
    feedback_charge(&q, 0, 4*TIMER_SLICE_TICKS);
    assert(q.task[0].level == 2);
    feedback_push(&q, 0); feedback_push(&q, 1);
    assert(feedback_pop(&q) == 1);
    feedback_push(&q, 1);
    feedback_boost(&q, 20*TIMER_SLICE_TICKS);
    assert(q.task[0].level == 0 && feedback_pop(&q) == 0);
    assert(feedback_pop(&q) == 1 && feedback_pop(&q) == USER_TASK_LIMIT);
}
```

### 4.2 `tests/guest/feedback.c`（短突发反复 `yield` 验证累计降级）

```c
/* Each CPU burst is much shorter than one quantum. */
static unsigned long now(void) {
    unsigned long tick;
    asm volatile("rdtime %0" : "=r"(tick) :: "memory");
    return tick;
}
static void call(unsigned long nr, unsigned long arg) {
    register unsigned long a0 asm("a0")=arg, a7 asm("a7")=nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
}
void _start(void) {
    unsigned long end=now()+4500000;
    do {
        unsigned long stop=now()+2000;
        while (now()<stop) {}
        call(3,0);
    } while (now()<end);
    call(2,37);
    __builtin_unreachable();
}
```

### 4.3 `tests/host/mlfq_check.py`

```python
"""把专用来宾放入临时程序盘，核对实际启用的 MLFQ。"""
import argparse
from pathlib import Path
import re
from shutil import copyfile
import tarfile
from tempfile import TemporaryDirectory
from qemu_session import run_command

def verify(output):
    counts=re.search(r'\[mlfq\] demotions=(\d+) boosts=(\d+) yield_demotions=(\d+)',output)
    result=re.search(r'\[procbench\] result=37 free_before=(\d+) free_after=(\d+)',output)
    if not counts or not result or result[1]!=result[2] or min(map(int,counts.groups()))<1:
        raise ValueError("降级、让出累计、提升或回收未得到验证："+output[-1500:])
    return counts.groups()

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("--qemu",required=True)
    p.add_argument("--kernel",type=Path,required=True)
    a=p.parse_args()
    with TemporaryDirectory() as tmp:
        d=Path(tmp)
        k=d/"kernel.elf"
        copyfile(a.kernel,k)
        copyfile(a.kernel.with_name("boot.tar"),d/"boot.tar")
        with tarfile.open(d/"boot.tar","a",format=tarfile.USTAR_FORMAT) as t:
            t.add(a.kernel.with_name("feedback.elf"),arcname="feedback.elf")
        counts=run_command(a.qemu,k,"procbench feedback.elf",verify)
        print("实际 MLFQ：降级 %s 次，提升 %s 次，在主动让出时累计耗尽配额 %s 次"%counts)
```

---

## 五、固定随机种子复测脚本（`tests/host/random_retest.py`）

使用三组固定种子 `7301`（短段 1–4 页 / 2 后台）、`19073`（中段 4–24 页 / 3 后台）、`41843`（长段 20–64 页 / 4 后台）动态交叉编译随机访存与随机睡眠来宾程序，核验同一 `boot.tar` 的 SHA-256，在 5 轮轮换中执行 75 次独立 QEMU 测量：

```python
"""在策略实验检出根目录运行 python3 random_retest.py --kernels ../measured"""
import argparse
import hashlib
import random
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path
from statistics import median
from collections import defaultdict

root = Path.cwd()
sys.path.insert(0, str(root / 'tests/host'))
from qemu_session import run_command
from mem_strategies import MARK, METRICS
from policy_bench import memory

def build(tmp, name, source, ld):
    src = tmp / (name + '.c')
    src.write_text(source)
    subprocess.run(['riscv64-linux-gnu-gcc', '-march=rv64gc', '-mabi=lp64','-mcmodel=medany',
                    '-mno-relax','-Os','-ffreestanding','-fno-builtin','-msmall-data-limit=0',
                    '-fno-pie','-nostdlib','-static','-no-pie','-Wl,--build-id=none',
                    '-Wl,-T,user/'+ld+'.ld','-o',str(tmp/name),str(src)], check=True)

def fixtures(tmp, seed, run_range, workers, kernels):
    rng = random.Random(seed)
    bursts = []
    remaining = 1024
    while remaining:
        length = min(remaining, rng.randint(*run_range))
        bursts.append((rng.randrange(128), length))
        remaining -= length
    base = (root/'tests/guest/mem_perf.c').read_text().split('static void mark')[0]
    source = base + '''
static volatile word cells[128*512] __attribute__((aligned(4096)));
static const unsigned char bursts[][2] = {BURSTS};
void _start(void) {
    int ok = 1;
    for(unsigned i=0;i<128;i++) cells[i*512]=i+SEED;
    call(18,700);
    for(unsigned b=0;b<sizeof(bursts)/sizeof(bursts[0]);b++)
        for(unsigned i=0;i<bursts[b][1];i++) {
            unsigned p=(bursts[b][0]+i)%128;
            ok &= cells[p*512]==p+SEED;
        }
    call(18,701);
    call(2,ok?37:1);
    __builtin_unreachable();
}
'''.replace('BURSTS',','.join('{%d,%d}'%pair for pair in bursts)).replace('SEED',str(seed)+'UL')
    build(tmp,'randmem.elf', source, 'memory')
    sleeps = [rng.randint(1,8) for _ in range(20)]
    arrivals = [rng.randint(1,6) for _ in range(workers)]
    src = (root/'tests/guest/wakeup.c').read_text().replace('WORKERS=4','WORKERS='+str(workers))
    src = src.replace('long pid[WORKERS];','static const unsigned arrivals[]={'+','.join(map(str,arrivals))+'}; long pid[WORKERS];')
    src = src.replace('pid[i]=sys(SPAWN','if(sys(SLEEP,arrivals[i],0,0)) finish(4); pid[i]=sys(SPAWN')
    src = src.replace('word before=now();','static const unsigned delays[]={'+','.join(map(str,sleeps))+'}; word delay=delays[i]; word before=now();')
    src = src.replace('sys(SLEEP,1,','sys(SLEEP,delay,').replace('after-before<TICKS_PER_MS','after-before<delay*TICKS_PER_MS').replace('after-before-TICKS_PER_MS','after-before-delay*TICKS_PER_MS')
    build(tmp,'randwake.elf',src,'user')
    archive=tmp/'boot.tar'
    shutil.copyfile(kernels/'00/boot.tar',archive)
    with tarfile.open(archive,'a',format=tarfile.USTAR_FORMAT) as tar:
        for name in ['randmem.elf','randwake.elf']:
            tar.add(tmp/name,arcname=name)
    print('种子',seed,'连续段长度范围',run_range,'段数',len(bursts),'工作进程',workers,'创建间隔ms',arrivals,'睡眠ms',sleeps,'归档SHA256',hashlib.sha256(archive.read_bytes()).hexdigest(),flush=True)
    for variant in ['00','10','01']:
        d=tmp/variant
        d.mkdir()
        shutil.copyfile(kernels/variant/'kernel.elf',d/'kernel.elf')
        (d/'boot.tar').symlink_to(archive)
    return sleeps

def mem_result(out):
    memory(out)
    marks={int(tag):dict(zip(METRICS,map(int,values))) for tag,_,*values in MARK.findall(out)}
    first,last=marks[700],marks[701]
    diff={key:last[key]-first[key] for key in METRICS}
    assert diff['read_bytes']==4096*(diff['read_req']+diff['prefetched'])
    return {'请求':diff['read_req'],'读取KiB':diff['read_bytes']/1024,'附带页':diff['prefetched'],'命中邻页':diff['useful'],'未用淘汰':diff['wasted'],'耗时ms':diff['tick']/10000}

def sched_result(out, n, sleeps):
    result=re.search(r'\[procbench\] result=37 free_before=(\d+) free_after=(\d+)',out)
    assert result and result[1]==result[2]
    late=list(map(int,re.findall(r'^@L (\d+)\r?$',out,re.M)))
    work=list(map(int,re.findall(r'^@W (\d+)\r?$',out,re.M)))
    waits=[int(v) for pid,v in re.findall(r'\[policy-wait\] pid=(\d+) max=(\d+)',out) if int(pid)>1]
    assert len(late)==20 and len(work)==len(waits)==n and min(work)>4
    return {'唤醒超时中位ms':median(late)/10000,'实际响应中位ms':median(s+t/10000 for s,t in zip(sleeps,late)),'后台最长等待ms':max(waits)/10000,'循环块/s':sum(work)/2}

def main():
    p=argparse.ArgumentParser()
    p.add_argument('--kernels',type=Path,default=Path('../measured'))
    kernels=p.parse_args().kernels.resolve()
    series=defaultdict(list)
    with tempfile.TemporaryDirectory() as folder:
        cases=[]
        for seed,span,n in [(7301,(1,4),2),(19073,(4,24),3),(41843,(20,64),4)]:
            tmp=Path(folder)/str(seed)
            tmp.mkdir()
            cases.append((seed,tmp,n,fixtures(tmp,seed,span,n,kernels)))
        for r in range(5):
            for seed,tmp,n,sleeps in cases[r%3:]+cases[:r%3]:
                runs=[('单页','00','memobserve-single randmem.elf'),('固定','00','memobserve randmem.elf'),('自适应','10','memobserve randmem.elf'),('RR','00','procbench randwake.elf'),('MLFQ','01','procbench randwake.elf')]
                for name,v,cmd in runs[r:]+runs[:r]:
                    parser=mem_result if 'memobserve' in cmd else lambda out:sched_result(out,n,sleeps)
                    values=run_command('qemu-system-riscv64',tmp/v/'kernel.elf',cmd,parser)
                    print('轮',r+1,seed,name,values,flush=True)
                    for k,value in values.items():
                        series[seed,name,k].append(value)
    for key,values in series.items():
        print('汇总',*key,round(median(values),4),[round(min(values),4),round(max(values),4)])
if __name__=='__main__':
    main()
```
