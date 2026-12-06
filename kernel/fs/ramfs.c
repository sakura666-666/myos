/* 提供文件查找、读写和持久化；用户按文件名访问的数据经过这里。 */

#include <console/printk.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/vm.h>

/* Root-only RAM filesystem. A successful create reserves a directory slot. */
struct vnode {
    u64 generation;
    char path[32];
    usize size;
    u8 data[1024];
};
static struct vnode nodes[16];

/* Each fixed directory slot owns two banks. Publish metadata after payload. */
struct record {
    u64 magic, generation, size;
    char path[32];
    u32 checksum_tag, crc;
    u8 padding[448];
};
#define RECORD_CRC_TAG 0x31435243U
static u32 crc_bytes(u32 crc, const u8 *data, usize length) {
    while (length--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((0U - (crc & 1U)) & 0xedb88320U);
    }
    return crc;
}

static u32 record_crc(const struct record *r, const u8 *data) {
    u32 crc = crc_bytes(~0U, (const u8 *)r, __builtin_offsetof(struct record, crc));
    return ~crc_bytes(crc, data, r->size);
}
_Static_assert(sizeof(struct record)==512,"disk record");
#define FS_MAGIC 0x4541535446533031UL
static bool mounted, unreadable_slots;
/* 从磁盘恢复文件槽。比较有效副本后，后续访问使用选定版本。 */
int vfs_init(void) {
    if (mounted) return 0;
    memset(nodes,0,sizeof(nodes));
    unreadable_slots = false;
    for (unsigned i=0;i<16;++i) {
        bool occupied = false;
        static const struct record empty;
        for (unsigned bank=0;bank<2;++bank) {
            struct record r;
            unsigned sector=i*6+bank*3;
            if (data_read(sector,&r)) return -K_EINVAL;
            if (!memcmp(&r, &empty, sizeof(r))) continue;
            occupied = true;
            if (r.magic != FS_MAGIC || !r.generation || r.generation % 2 != bank ||
                r.size > sizeof(nodes[i].data) || r.path[0] != '/' || r.path[31]) continue;
            if (r.generation <= nodes[i].generation) continue;
            bool legacy = !memcmp(&r.checksum_tag, &empty.checksum_tag,
                                  sizeof(r) - __builtin_offsetof(struct record, checksum_tag));
            if (!legacy && r.checksum_tag != RECORD_CRC_TAG) continue;
            u8 data[sizeof(nodes[i].data)];
            if (data_read(sector+1,data) || data_read(sector+2,data+512)) return -K_EINVAL;
            if (!legacy && record_crc(&r, data) != r.crc) continue;
            memcpy(nodes[i].data, data, sizeof(data));
            memcpy(nodes[i].path,r.path,sizeof(r.path));
            nodes[i].size=r.size;
            nodes[i].generation=r.generation;
        }
        if (occupied && !nodes[i].generation) {
            unreadable_slots = true;
            printk("[fs] no valid bank for slot %u\n", i);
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
    if (!gen) return -K_EINVAL;
    r.checksum_tag = RECORD_CRC_TAG;
    r.crc = record_crc(&r, next->data);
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
    /* An unknown name may belong to an unreadable slot. Preserve both banks. */
    if (unreadable_slots) return -K_EINVAL;
    if (!create) return -K_ENOENT;
    if (!empty) return -K_ENOSPC;
    struct vnode created={0};
    memcpy(created.path,path,len+1);
    if (persist(empty,&created)) return -K_EINVAL;
    *result = empty;
    return 0;
}

usize file_remaining(const struct file_handle *f) {
    return f->offset < f->node->size ? f->node->size - f->offset : 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node) return -K_EBADF;
    usize left = file_remaining(f);
    if (!left) return 0;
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

/* A recovery point uses sectors outside the live file banks and below swap. */
#define POINT_BASE 96UL
#define POINT_MAGIC 0x4553545250433031UL
_Static_assert(sizeof(nodes) / sizeof(nodes[0]) * 6 <= POINT_BASE, "live file overlap");
_Static_assert(POINT_BASE + 6 <= SWAP_SECTOR(0, 0), "swap overlap");
struct point_header {
    u64 magic, generation;
    u32 size;
    char path[32];
    u32 crc;
    u8 reserved[456];
};
_Static_assert(sizeof(struct point_header) == 512, "point sector");
struct point {
    struct point_header header;
    u8 data[1024];
};
static u32 point_crc(struct point *p) {
    u32 crc = crc_bytes(~0U, (const u8 *)&p->header, __builtin_offsetof(struct point_header, crc));
    return ~crc_bytes(crc, p->data, sizeof(p->data));
}

/* Read both seals. Device errors abort; an invalid seal cannot outrank a valid one. */
static int read_point(struct point *best, struct point *older, const char *path) {
    static const struct point_header empty;
    bool occupied = false, valid = false;
    best->header.generation = 0;
    if (older) older->header.generation = 0;
    for (unsigned bank = 0; bank < 2; ++bank) {
        struct point candidate;
        struct point_header *h = &candidate.header;
        u64 sector = POINT_BASE + bank * 3;
        if (data_read(sector, h)) return -K_EINVAL;
        if (!memcmp(h, &empty, sizeof(empty))) continue;
        occupied = true;
        if (h->magic != POINT_MAGIC || !h->generation || h->generation % 2 != bank ||
            h->size > sizeof(candidate.data) || h->path[0] != '/' || h->path[31]) continue;
        if (data_read(sector + 1, candidate.data) ||
            data_read(sector + 2, candidate.data + 512)) return -K_EINVAL;
        if (point_crc(&candidate) != h->crc) continue;
        valid = true;
        if (path && strcmp(path, h->path)) continue;
        if (h->generation > best->header.generation) {
            if (older && best->header.generation) *older = *best;
            *best = candidate;
        } else if (older) {
            *older = candidate;
        }
    }
    if (best->header.generation) return 0;
    return occupied && !valid ? -K_EINVAL : -K_ENOENT;
}

int vfs_checkpoint(const char *path) {
    struct vnode *node;
    int rc = vfs_lookup(path, &node);
    if (rc) return rc;
    struct point p = {0};
    rc = read_point(&p, NULL, NULL);
    if (rc && rc != -K_ENOENT) return rc;
    u64 generation = p.header.generation + 1;
    if (!generation) return -K_EINVAL;
    p.header = (struct point_header){.magic = POINT_MAGIC, .generation = generation,
                                     .size = node->size};
    memcpy(p.header.path, node->path, sizeof(p.header.path));
    memcpy(p.data, node->data, sizeof(p.data));
    p.header.crc = point_crc(&p);
    u64 sector = POINT_BASE + generation % 2 * 3;
    if (data_write_pair(sector + 1, p.data) || block_write(sector, &p.header))
        return -K_EINVAL;
    return 0;
}

/* With a destination, publish a new file in one commit. Never clobber an existing copy. */
int vfs_recover(const char *source, const char *destination) {
    struct point p;
    int rc = read_point(&p, NULL, source);
    if (rc) return rc;
    const char *path = destination ? destination : source;
    struct vnode *slot;
    rc = vfs_lookup(path, &slot);
    if (destination) {
        if (!rc) return -K_EEXIST;
        if (rc != -K_ENOENT) return rc;
        for (usize i = 0; i < sizeof(nodes) / sizeof(nodes[0]); ++i) {
            if (!nodes[i].path[0]) { slot = &nodes[i]; break; }
        }
        if (!slot) return -K_ENOSPC;
    } else if (rc) return rc;
    struct vnode next = {.size = p.header.size};
    memcpy(next.path, path, strlen(path) + 1);
    memcpy(next.data, p.data, sizeof(next.data));
    return persist(slot, &next);
}

/* Remove one sealed edit, preserving disjoint later changes. Validate before publishing. */
int vfs_unwrite(const char *path) {
    struct point before, after;
    int rc = read_point(&after, &before, path);
    if (rc) return rc;
    if (!before.header.generation || before.header.generation + 1 != after.header.generation ||
        strcmp(path, before.header.path) || strcmp(path, after.header.path)) return -K_ENOENT;
    struct vnode *live;
    rc = vfs_lookup(path, &live);
    if (rc) return rc;
    if (before.header.size != after.header.size || live->size != after.header.size)
        return -K_EINVAL;
    struct vnode next = *live;
    bool changed = false;
    for (usize i = 0; i < live->size; ++i) {
        if (before.data[i] == after.data[i] || live->data[i] == before.data[i]) continue;
        if (live->data[i] != after.data[i]) return -K_EAGAIN;
        next.data[i] = before.data[i];
        changed = true;
    }
    return changed ? persist(live, &next) : 0;
}
