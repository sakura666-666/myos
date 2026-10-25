#ifndef EASTOS_PROCESS_H
#define EASTOS_PROCESS_H
#include <arch/riscv/context.h>
enum process_state { PROC_UNUSED, PROC_READY, PROC_RUNNING, PROC_BLOCKED, PROC_ZOMBIE };
struct process {
    int pid;
    enum process_state state;
    struct cpu_context context;
    void *kernel_stack;
    void *page_table;
};
/* TODO：PID 分配、PCB 表、用户地址空间、创建与回收。 */
int process_init(void);
#endif
