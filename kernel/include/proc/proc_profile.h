#pragma once
#include <kernel/types.h>

struct user_task;
enum proc_profile_reason { PROC_PROFILE_YIELD, PROC_PROFILE_TIMER, PROC_PROFILE_OTHER };
extern bool proc_profile_active;
u64 proc_profile_tick(void);
void proc_profile_start(unsigned slots);
void proc_profile_finish(void);
void proc_profile_ready(unsigned slot, u64 tick);
void proc_profile_dispatch(const struct user_task *t, u64 tick);
void proc_profile_deschedule(const struct user_task *t, enum proc_profile_reason reason, u64 tick);
void proc_profile_runtime(const struct user_task *t, u64 elapsed);
void proc_profile_spawn(u64 elapsed, i64 rc, unsigned slots);
void proc_profile_reap(void);
void proc_profile_slots(unsigned slots);
void proc_profile_exit(const struct user_task *t, u64 elapsed);
i64 proc_profile_mark(const struct user_task *t, u64 tag);
void user_proc_benchmark(const char *name);
