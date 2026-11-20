#ifndef EASTOS_STUBS_H
#define EASTOS_STUBS_H

#include <arch/riscv/context.h>
#include <kernel/types.h>

/* 未实现的子系统接口，实现时迁入对应模块。 */

/* TODO：Sv39 页表、权限和 TLB 刷新；当前 S-mode 使用物理地址。 */
int vm_init(void);
int vm_map(uptr va, uptr pa, usize size, u64 flags);

/* TODO：M-mode 定时器转发或其他明确的 S-mode 定时方案。 */
int timer_init(void);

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

/* TODO：就绪队列、时间片、上下文切换策略。 */
int scheduler_init(void);

/* 项目自己的编号；当前未接入用户态 trap。 */
enum syscall_number { SYS_WRITE = 1, SYS_EXIT = 2, SYS_YIELD = 3 };
i64 syscall_dispatch(u64 number, const u64 args[6]);

/* TODO：virtio-blk 驱动，sector 单位为 512 字节。 */
int block_read(u64 sector, void *buffer);
int block_write(u64 sector, const void *buffer);

/* TODO：inode、目录、路径查找、文件描述符及磁盘文件系统。 */
struct vnode;
int vfs_init(void);
int vfs_open(const char *path, struct vnode **result);

#endif
