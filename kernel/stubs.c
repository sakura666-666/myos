#include <kernel/stubs.h>
#include <kernel/compiler.h>
#include <kernel/error.h>

int vm_init(void) {
    return -K_ENOSYS;
}

int vm_map(uptr va, uptr pa, usize size, u64 flags) {
    UNUSED(va);
    UNUSED(pa);
    UNUSED(size);
    UNUSED(flags);
    return -K_ENOSYS;
}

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

int block_read(u64 sector, void *buffer) {
    UNUSED(sector);
    UNUSED(buffer);
    return -K_ENOSYS;
}

int block_write(u64 sector, const void *buffer) {
    UNUSED(sector);
    UNUSED(buffer);
    return -K_ENOSYS;
}

int vfs_init(void) {
    return -K_ENOSYS;
}

int vfs_open(const char *path, struct vnode **result) {
    UNUSED(path);
    if (result) *result = NULL;
    return -K_ENOSYS;
}
