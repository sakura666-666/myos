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
enum syscall_number { SYS_WRITE = 1, SYS_EXIT = 2, SYS_YIELD = 3, SYS_OPEN, SYS_READ, SYS_CLOSE, SYS_GETPID, SYS_SPAWN, SYS_WAIT, SYS_SLEEP, SYS_GETCHAR, SYS_LIST, SYS_OPEN_EXISTING, SYS_UNLINK, SYS_SEEK, SYS_MKDIR, SYS_LIST_PATH };
i64 syscall_dispatch(u64 number, const u64 args[6]);

/* virtio-blk 接口，sector 单位为 512 字节；*_many 一次最多 8 个连续扇区。 */
int data_read(u64 sector, void *buffer);
int block_read(u64 sector, void *buffer);
int block_write(u64 sector, const void *buffer);
int block_read_many(u64 sector, void *buffer, unsigned sectors);
int data_read_many(u64 sector, void *buffer, unsigned sectors);
int data_write_many(u64 sector, const void *buffer, unsigned sectors);

/* TODO：inode、目录、路径查找、文件描述符及磁盘文件系统。 */
struct vnode;
struct file_handle {
    struct vnode *node;
    usize offset;
};
i64 file_read(struct file_handle *file, void *dst, usize len);
i64 file_write(struct file_handle *file, const void *src, usize len);
i64 file_seek(struct file_handle *file, usize offset);
int vfs_list(const char *path);
int vfs_init(void);
int vfs_lookup(const char *path, struct vnode **result);
int vfs_open(const char *path, struct vnode **result);
int vfs_unlink(const char *path);
int vfs_mkdir(const char *path);
void fs_stats_print(void);

#endif
