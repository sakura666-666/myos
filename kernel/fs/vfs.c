#include <fs/vfs.h>
#include <kernel/compiler.h>
#include <kernel/error.h>
int vfs_init(void) { return -K_ENOSYS; }
int vfs_open(const char *path, struct vnode **result) {
    UNUSED(path);
    if (result) *result = NULL;
    return -K_ENOSYS;
}
