/* 提供文件查找、读写和持久化；用户按文件名访问的数据经过这里。 */

#include <console/printk.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>

/* Root-only RAM filesystem. A successful create reserves a directory slot. */
struct vnode {
    u64 generation;
    char path[32];
    usize size;
    u8 data[1024];
};
static struct vnode nodes[16];

/* Each fixed directory slot owns two banks. Publish metadata after payload. */
struct record { u64 magic, generation, size; char path[32]; u8 padding[456]; };
_Static_assert(sizeof(struct record)==512,"disk record");
#define FS_MAGIC 0x4541535446533031UL
static bool mounted;
/* 从磁盘恢复文件槽。比较有效副本后，后续访问使用选定版本。 */
int vfs_init(void) {
    if (mounted) return 0;
    memset(nodes,0,sizeof(nodes));
    for (unsigned i=0;i<16;++i) {
        for (unsigned bank=0;bank<2;++bank) {
            struct record r;
            unsigned sector=i*6+bank*3;
            if (data_read(sector,&r)) return -K_EINVAL;
            if (!r.magic) continue;
            if (r.magic!=FS_MAGIC || r.size>1024 || r.path[0]!='/' || r.path[31]) return -K_EINVAL;
            if (r.generation<=nodes[i].generation) continue;
            struct vnode *n=&nodes[i];
            if (data_read(sector+1,n->data) || data_read(sector+2,n->data+512)) return -K_EINVAL;
            memcpy(n->path,r.path,32); n->size=r.size; n->generation=r.generation;
        }
    }
    mounted=true;
    return 0;
}
/* 更新非当前副本，磁盘写入成功后再发布内存中的新版本。 */
static int persist(struct vnode *slot,struct vnode *next) {
    u64 gen=slot->generation+1;
    u64 sector=(slot-nodes)*6+(gen%2)*3;
    struct record r={.magic=FS_MAGIC,.generation=gen,.size=next->size};
    memcpy(r.path,next->path,32);
    _Static_assert(sizeof(next->data) == 2 * 512, "two payload sectors per bank");
    if (data_write_pair(sector + 1, next->data) || block_write(sector, &r))
        return -K_EINVAL;
    /* 磁盘提交已成功，此时才让后续读取看到新版本。 */
    next->generation=gen; *slot=*next;
    return 0;
}

/* 统一处理按名查找和创建，调用者通过 create 决定缺失文件的行为。 */
static int open_node(const char *path, struct vnode **result, bool create) {
    if (vfs_init()) return -K_EINVAL;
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
    if (!create) return -K_ENOENT;
    if (!empty) return -K_ENOSPC;
    struct vnode created={0};
    memcpy(created.path,path,len+1);
    if (persist(empty,&created)) return -K_EINVAL;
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
    struct vnode next=*f->node;
    memcpy(next.data+f->offset,src,len);
    if (f->offset+len>next.size) next.size=f->offset+len;
    if (persist(f->node,&next)) return -K_EINVAL;
    f->offset+=len;
    return len;
}

int vfs_list(void) {
    if (vfs_init()) return -K_EINVAL;
    for (unsigned i=0;i<16;++i) if (nodes[i].path[0]) printk("%s\n",nodes[i].path);
    return 0;
}

int vfs_open(const char *path, struct vnode **result) { return open_node(path,result,true); }
int vfs_lookup(const char *path, struct vnode **result) { return open_node(path,result,false); }
