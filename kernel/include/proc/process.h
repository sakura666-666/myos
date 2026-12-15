/* 声明进程管理和运行相关接口，连接调度、装载和陷入路径。 */

#pragma once
#include <arch/riscv/trap.h>
#include <compat/stubs.h>
#include <mm/page.h>
#define USER_TASK_LIMIT 8
#define USER_OPEN_FILES 16
#define USER_RESIDENT_PAGES 32
#define PTE_A 64UL
#define PTE_D 128UL
#define USER_TEXT 0x40000000UL
#define USER_STACK (USER_TEXT + 511 * PAGE_SIZE)
#define STACK_LIMIT 16
#define MAP_BASE (USER_TEXT + 288 * PAGE_SIZE)
#define MAP_PAGES 128
struct user_context {
    struct trap_frame regs;
    uptr kernel_sp;
};
_Static_assert(__builtin_offsetof(struct user_context, kernel_sp) == TF_SIZE, "kernel stack offset");
extern void user_step(struct user_context *ctx);

struct user_task {
    struct user_context ctx;
    u8 *stack;
    unsigned stack_extra;
    bool mapped[MAP_PAGES];
    struct open_file *files[USER_OPEN_FILES];
    unsigned backing;
    u64 *table, *middle, *leaf;
    usize data_size;
    unsigned slot, hand;
    unsigned last_fault_page, sequential_faults;
    struct { u8 *frame; unsigned page; bool speculative; } resident[USER_RESIDENT_PAGES];
    struct mem_observation {
        u64 faults, read_req, read_bytes, prefetched, useful, wasted;
        u64 groups, already_mapped, insufficient_slots, block_unavailable;
    } observation;
    bool owns_backing;
    u8 *owned_text;
    bool input_wait, trap_pending;
    unsigned parent, waiting;
    u64 wake_time;
    unsigned pid;
    enum process_state state;
    i64 status;
};

void select_table(u64 *table);
bool prepare_task(struct user_task *t, const u8 *text);
bool handle_data_fault(struct user_task *t, uptr addr);
u8 *data_page(struct user_task *t,uptr addr);
void release_task(struct user_task *t);
void claim_task_backing(struct user_task *t);
i64 mem_observe_mark(struct user_task *t, u64 tag);
i64 mem_check_residency(const struct user_task *t, uptr address);
void select_kernel_table(void);
struct sched_sample {
    u64 arrival, first_dispatch, ready_since, waiting, finish;
    unsigned dispatches;
    bool finished;
};
unsigned run_tasks(struct user_task *,usize,const u8 *);
unsigned run_tasks_profiled(struct user_task *,usize,const u8 *,struct sched_sample *);

bool worker_start(struct user_task *);
bool worker_try_join(void);
u64 worker_count(void);
u8 *private_page(struct user_task *, uptr);
bool private_range(struct user_task *, uptr);
i64 map_private(struct user_task *, uptr, usize, bool);
unsigned unused_backing(void);
int copy_space(struct user_task *,struct user_task *);
void close_files(struct user_task *);
bool io_dispatch(void);
u64 io_turns(void);
