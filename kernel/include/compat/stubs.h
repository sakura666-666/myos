/* 汇集骨架接口和系统调用编号，查用户 ecall 的编号可从这里开始。 */

#ifndef EASTOS_STUBS_H
#define EASTOS_STUBS_H

#include <arch/riscv/context.h>
#include <kernel/types.h>

/* 未实现的子系统接口，实现时迁入对应模块。 */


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
enum syscall_number { SYS_WRITE = 1, SYS_EXIT = 2, SYS_YIELD = 3, SYS_OPEN, SYS_READ, SYS_CLOSE, SYS_GETPID, SYS_SPAWN, SYS_WAIT, SYS_SLEEP, SYS_GETCHAR, SYS_LIST, SYS_OPEN_EXISTING, SYS_MEM_OBSERVE = 18, SYS_MEM_RESIDENCY = 19, SYS_PROC_PROFILE_MARK = 20 };
i64 syscall_dispatch(u64 number, const u64 args[6]);

/* TODO：virtio-blk 驱动，sector 单位为 512 字节。 */
int data_read(u64 sector, void *buffer);
int block_read(u64 sector, void *buffer);
int swap_zero_range(u64 sector, unsigned bytes);
int swap_read_block(u64 sector, void *base);
int swap_transfer_page(u64 sector, void *page, bool write);
int block_write(u64 sector, const void *buffer);
int data_write_pair(u64 sector, const void *buffer);
int data_transfer_page(u64 sector, void *page, bool write);
u64 data_capacity(void);

/* TODO：inode、目录、路径查找、文件描述符及磁盘文件系统。 */
struct vnode;
struct file_handle {
    struct vnode *node;
    usize offset;
};
usize file_remaining(const struct file_handle *file);
i64 file_read(struct file_handle *file, void *dst, usize len);
i64 file_write(struct file_handle *file, const void *src, usize len);
int vfs_list(void);
int vfs_unwrite(const char *path);
int vfs_checkpoint(const char *path);
int vfs_recover(const char *source, const char *destination);
int vfs_init(void);
int vfs_lookup(const char *path, struct vnode **result);
int vfs_open(const char *path, struct vnode **result);

#endif
