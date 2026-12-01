#include <kernel/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>

/* Root-only RAM filesystem. A successful create reserves a directory slot. */
struct vnode {
    char path[32];
    usize size;
    u8 data[1024];
};
static struct vnode nodes[16];

int vfs_init(void) { return 0; } /* BSS supplies the empty root at boot. */

int vfs_open(const char *path, struct vnode **result) {
    if (!result) return -K_EINVAL;
    *result = NULL;
    if (!path || path[0] != '/' || !path[1]) return -K_EINVAL;
    usize len = strlen(path);
    if (len >= sizeof(nodes[0].path)) return -K_EINVAL;
    for (usize i = 1; i < len; ++i)
        if (path[i] == '/') return -K_EINVAL;
    struct vnode *empty = NULL;
    for (usize i = 0; i < sizeof(nodes)/sizeof(nodes[0]); ++i) {
        if (!strcmp(nodes[i].path, path)) {
            *result = &nodes[i];
            return 0;
        }
        if (!empty && !nodes[i].path[0]) empty = &nodes[i];
    }
    if (!empty) return -K_ENOSPC;
    memcpy(empty->path, path, len + 1);
    *result = empty;
    return 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node) return -K_EBADF;
    usize left = f->node->size - f->offset;
    if (len > left) len = left;
    memcpy(dst, f->node->data + f->offset, len);
    f->offset += len;
    return len;
}

i64 file_write(struct file_handle *f, const void *src, usize len) {
    if (!f || !f->node) return -K_EBADF;
    if (len > sizeof(f->node->data) - f->offset) return -K_ENOSPC;
    memcpy(f->node->data + f->offset, src, len);
    f->offset += len;
    if (f->offset > f->node->size) f->node->size = f->offset;
    return len;
}
