/* 保留早期骨架的占位实现。阅读当前进程调度从 process.c 的 run_tasks 开始。 */

#include <compat/stubs.h>
#include <kernel/compiler.h>
#include <kernel/error.h>

int timer_init(void) {
    return -K_ENOSYS;
}

int process_init(void) {
    return -K_ENOSYS;
}

int scheduler_init(void) {
    return -K_ENOSYS;
}

i64 syscall_dispatch(u64 number, const u64 args[6]) {
    UNUSED(number);
    UNUSED(args);
    return -K_ENOSYS;
}
