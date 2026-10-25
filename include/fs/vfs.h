#ifndef EASTOS_VFS_H
#define EASTOS_VFS_H
#include <kernel/types.h>
/* TODO：inode、目录、路径查找、文件描述符及磁盘文件系统。 */
struct vnode;
int vfs_init(void);
int vfs_open(const char *path, struct vnode **result);
#endif
