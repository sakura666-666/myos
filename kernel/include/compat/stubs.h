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

/* 项目自己的编号；参数与返回值的完整约定见 README「系统调用 ABI」一节。
 * 文件系统统一走同一个后端，编号不按路径名或文件名分派。 */
enum syscall_number { SYS_WRITE = 1, SYS_EXIT = 2, SYS_YIELD = 3, SYS_OPEN, SYS_READ, SYS_CLOSE, SYS_GETPID, SYS_SPAWN, SYS_WAIT, SYS_SLEEP, SYS_GETCHAR, SYS_LIST, SYS_OPEN_EXISTING, SYS_MEM_OBSERVE = 18, SYS_MEM_RESIDENCY = 19, SYS_PROC_PROFILE_MARK = 20,
                      SYS_MKDIR = 21, SYS_DIRLIST = 22, SYS_RENAME = 23, SYS_UNLINK = 24,
                      SYS_SEEK = 25, SYS_OPEN_APPEND = 26, SYS_OPEN_TRUNC = 27, SYS_OPEN_EXCL = 28, SYS_MMAP = 29, SYS_MUNMAP = 30, SYS_FORK = 31, SYS_EXEC = 32, SYS_DUP = 33, SYS_GETPPID = 34 };
i64 syscall_dispatch(u64 number, const u64 args[6]);

/* virtio-blk 驱动，sector 单位为 512 字节。 */
int data_read(u64 sector, void *buffer);
int block_read(u64 sector, void *buffer);
int swap_zero_range(u64 sector, unsigned bytes);
int swap_read_block(u64 sector, void *base);
int swap_transfer_page(u64 sector, void *page, bool write);
int block_write(u64 sector, const void *buffer);
int data_write_pair(u64 sector, const void *buffer);
int data_transfer_page(u64 sector, void *page, bool write);
u64 data_capacity(void);

/* inode、目录、路径查找、文件描述符及磁盘文件系统。 */
struct vnode;
struct file_handle {
    struct vnode *node;
    usize offset;
    u32 flags;
    u32 index;
};
usize file_remaining(const struct file_handle *file);
i64 file_read(struct file_handle *file, void *dst, usize len);
i64 file_write(struct file_handle *file, const void *src, usize len);
/* 打开方式：统一入口，不允许按路径名挑后端。 */
enum vfs_open_mode { VFS_OPEN_CREATE = 0, VFS_OPEN_EXISTING, VFS_OPEN_APPEND, VFS_OPEN_TRUNC, VFS_OPEN_EXCL };
#define VFS_HANDLE_APPEND 1u
int vfs_open_mode(const char *path, u32 mode, struct file_handle *file);
int vfs_close(struct file_handle *file);
i64 vfs_seek(struct file_handle *file, i64 offset, u32 whence);
int vfs_mkdir(const char *path);
int vfs_dirlist(const char *path);
int vfs_rename(const char *old_path, const char *new_path);
int vfs_unlink(const char *path);
void vfs_release_all(struct file_handle *files, unsigned count);
int vfs_list(void);
int vfs_unwrite(const char *path);
int vfs_checkpoint(const char *path);
int vfs_recover(const char *source, const char *destination);
int vfs_init(void);
int vfs_lookup(const char *path, struct vnode **result);
int vfs_open(const char *path, struct vnode **result);

void cache_trim(void);
void cache_stats(u64 *,u64 *,u64 *,u64 *);
void block_stats(u64 *,u64 *);
#endif
