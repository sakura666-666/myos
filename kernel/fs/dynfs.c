/* 按需分配的动态文件系统，保留原 ramfs.c 的 16×6 扇区布局不动。
 * 目录/文件信息全部在盘尾元数据区，数据区从扇区 16512 起。 */

#include <console/printk.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/page.h>

#define DFS_DATA_START 16512UL
#define DFS_INODES 768
#define DFS_DIRECT 32
#define DFS_PTRS 1024
#define DFS_BLOCKS_MAX 1048576UL
#define DFS_ITABLE_SECTORS 384
#define DFS_META_FIXED (2 + DFS_ITABLE_SECTORS)
#define DFS_MAGIC 0x4541535446533035UL

enum { DF_USED = 1, DF_DIR = 2, DF_DELETED = 4 };
enum { DF_APPEND = 1, DF_TRUNC = 2, DF_EXCL = 4 };

struct dfs_inode {
    u32 size;
    u32 direct[DFS_DIRECT];
    u32 ind1, ind2;
    u16 parent;
    u16 flags;
    u16 reserved;
    u8 name[64];
    u8 padding[46];
};
_Static_assert(sizeof(struct dfs_inode) == 256, "dfs inode");

struct dfs_super {
    u64 magic;
    u32 version, block_size, data_start, data_blocks, inode_count, meta_start, bitmap_sectors;
    u8 padding[512 - 36];
};
_Static_assert(sizeof(struct dfs_super) == 512, "dfs superblock");

static struct dfs_inode inodes[DFS_INODES];
static u8 inode_bitmap[DFS_INODES / 8];
static u8 block_bitmap[DFS_BLOCKS_MAX / 8];
static u16 open_count[DFS_INODES];
static u8 dfs_io[PAGE_SIZE] __attribute__((aligned(8)));
static u8 dfs_map[PAGE_SIZE] __attribute__((aligned(8)));
static u8 dfs_map2[PAGE_SIZE] __attribute__((aligned(8)));
static bool dfs_mounted;
static u32 dfs_blocks;
static u32 dfs_bs;
static u64 dfs_meta;
static u32 dfs_hint;

static u64 dfs_sector(u32 block) {
    return DFS_DATA_START + (u64)block * (PAGE_SIZE / 512);
}
static u64 dfs_itable(void) { return dfs_meta + 2 + dfs_bs; }

static bool bit_test(const u8 *map, u32 bit) {
    return (map[bit / 8] & (1U << (bit % 8))) != 0;
}
static void bit_set(u8 *map, u32 bit) { map[bit / 8] |= (u8)(1U << (bit % 8)); }
static void bit_clear(u8 *map, u32 bit) { map[bit / 8] &= (u8)~(1U << (bit % 8)); }

static int dfs_sync_inode(u16 ino) {
    u8 buf[512];
    memcpy(buf, &inodes[(ino / 2) * 2], sizeof(buf));
    return block_write(dfs_itable() + ino / 2, buf);
}
static int dfs_sync_ibitmap(void) {
    return block_write(dfs_meta + 1, inode_bitmap);
}
static int dfs_sync_bbitmap(u32 block) {
    return block_write(dfs_meta + 2 + block / 4096, block_bitmap + (block / 4096) * 512);
}

static int dfs_format(u32 blocks, u32 bs) {
    u32 meta_sectors = DFS_META_FIXED + bs;
    for (u64 sector = dfs_meta; sector < dfs_meta + meta_sectors; ) {
        u32 bytes = (u32)((dfs_meta + meta_sectors - sector) * 512);
        if (bytes > PAGE_BLOCK_SIZE) bytes = PAGE_BLOCK_SIZE;
        if (swap_zero_range(sector, bytes)) return -K_EINVAL;
        sector += bytes / 512;
    }
    memset(inodes, 0, sizeof(inodes));
    memset(inode_bitmap, 0, sizeof(inode_bitmap));
    memset(block_bitmap, 0, sizeof(block_bitmap));
    memset(open_count, 0, sizeof(open_count));
    inodes[0].flags = DF_USED | DF_DIR;
    inodes[0].parent = 0;
    bit_set(inode_bitmap, 0);
    bit_set(block_bitmap, 0);
    if (dfs_sync_inode(0) || dfs_sync_ibitmap() || dfs_sync_bbitmap(0)) return -K_EINVAL;
    struct dfs_super sb = {
        .magic = DFS_MAGIC, .version = 1, .block_size = PAGE_SIZE,
        .data_start = DFS_DATA_START, .data_blocks = blocks,
        .inode_count = DFS_INODES, .meta_start = (u32)dfs_meta, .bitmap_sectors = bs,
    };
    return block_write(dfs_meta, &sb);
}

static int dfs_mount(void) {
    u64 capacity = data_capacity();
    u32 bs = 1, blocks = 0;
    for (unsigned iter = 0; iter < 6; ++iter) {
        u32 meta_sectors = DFS_META_FIXED + bs;
        if (capacity < DFS_DATA_START + meta_sectors + 8) return 0;
        u32 max_blocks = (u32)((capacity - DFS_DATA_START - meta_sectors) / (PAGE_SIZE / 512));
        blocks = max_blocks > DFS_BLOCKS_MAX ? (u32)DFS_BLOCKS_MAX : max_blocks;
        u32 need = (blocks + 4095) / 4096;
        if (!need) need = 1;
        if (need == bs) break;
        bs = need;
    }
    u32 meta_sectors = DFS_META_FIXED + bs;
    if (capacity < DFS_DATA_START + meta_sectors + 8) return 0;
    u32 max_blocks = (u32)((capacity - DFS_DATA_START - meta_sectors) / (PAGE_SIZE / 512));
    dfs_bs = bs;
    dfs_meta = (blocks == max_blocks) ? capacity - meta_sectors
                                      : DFS_DATA_START + (u64)blocks * (PAGE_SIZE / 512);
    struct dfs_super sb;
    if (data_read(dfs_meta, &sb)) return -K_EINVAL;
    if (sb.magic != DFS_MAGIC || sb.version != 1 || sb.block_size != PAGE_SIZE ||
        sb.data_start != DFS_DATA_START || sb.data_blocks != blocks ||
        sb.inode_count != DFS_INODES || sb.meta_start != (u32)dfs_meta ||
        sb.bitmap_sectors != bs || !(sb.data_start)) {
        if (dfs_format(blocks, bs)) return -K_EINVAL;
    }
    dfs_blocks = blocks;
    dfs_hint = 1;
    if (data_read(dfs_meta + 1, inode_bitmap)) return -K_EINVAL;
    for (u32 i = 0; i < bs; ++i)
        if (data_read(dfs_meta + 2 + i, block_bitmap + i * 512)) return -K_EINVAL;
    for (u32 i = 0; i < DFS_ITABLE_SECTORS; ++i)
        if (data_read(dfs_itable() + i, (u8 *)inodes + i * 512)) return -K_EINVAL;
    if (!(inodes[0].flags & DF_USED) || !(inodes[0].flags & DF_DIR)) {
        if (dfs_format(blocks, bs)) return -K_EINVAL;
    }
    if (!bit_test(block_bitmap, 0)) {
        bit_set(block_bitmap, 0);
        if (dfs_sync_bbitmap(0)) return -K_EINVAL;
    }
    dfs_mounted = true;
    return 0;
}

static int dfs_init(void) {
    if (dfs_mounted) return 0;
    if (dfs_mount()) return -K_EINVAL;
    return dfs_mounted ? 0 : -K_EINVAL;
}

static u32 dfs_free_blocks(void) {
    u32 n = 0;
    for (u32 i = 1; i < dfs_blocks; ++i) if (!bit_test(block_bitmap, i)) ++n;
    return n;
}

static i64 dfs_alloc_block(bool zero) {
    for (u32 n = 0; n < dfs_blocks; ++n) {
        u32 block = (dfs_hint + n) % dfs_blocks;
        if (bit_test(block_bitmap, block)) continue;
        bit_set(block_bitmap, block);
        if (dfs_sync_bbitmap(block)) return -K_EINVAL;
        dfs_hint = (block + 1) % dfs_blocks;
        if (zero && swap_zero_range(dfs_sector(block), PAGE_SIZE)) return -K_EINVAL;
        return block;
    }
    return -K_ENOSPC;
}
static void dfs_free_block(u32 block) {
    if (!block || block >= dfs_blocks) return;
    bit_clear(block_bitmap, block);
    dfs_sync_bbitmap(block);
    if (block < dfs_hint) dfs_hint = block;
}

static i64 dfs_block(u16 ino, u32 logical, bool create, u32 *out) {
    struct dfs_inode *ip = &inodes[ino];
    *out = 0;
    if (logical < DFS_DIRECT) {
        if (!ip->direct[logical]) {
            if (!create) return 0;
            i64 b = dfs_alloc_block(false);
            if (b < 0) return b;
            ip->direct[logical] = (u32)b;
        }
        *out = ip->direct[logical];
        return 0;
    }
    logical -= DFS_DIRECT;
    if (logical < DFS_PTRS) {
        if (!ip->ind1) {
            if (!create) return 0;
            i64 b = dfs_alloc_block(true);
            if (b < 0) return b;
            ip->ind1 = (u32)b;
        }
        if (swap_transfer_page(dfs_sector(ip->ind1), dfs_map, false)) return -K_EINVAL;
        u32 *map = (u32 *)dfs_map;
        if (!map[logical]) {
            if (!create) return 0;
            i64 b = dfs_alloc_block(false);
            if (b < 0) return b;
            map[logical] = (u32)b;
            if (swap_transfer_page(dfs_sector(ip->ind1), dfs_map, true)) return -K_EINVAL;
        }
        *out = map[logical];
        return 0;
    }
    logical -= DFS_PTRS;
    if (logical >= DFS_PTRS * DFS_PTRS) return -K_EINVAL;
    if (!ip->ind2) {
        if (!create) return 0;
        i64 b = dfs_alloc_block(true);
        if (b < 0) return b;
        ip->ind2 = (u32)b;
    }
    if (swap_transfer_page(dfs_sector(ip->ind2), dfs_map, false)) return -K_EINVAL;
    u32 *map2 = (u32 *)dfs_map;
    u32 first = logical / DFS_PTRS, second = logical % DFS_PTRS;
    if (!map2[first]) {
        if (!create) return 0;
        i64 b = dfs_alloc_block(true);
        if (b < 0) return b;
        map2[first] = (u32)b;
        if (swap_transfer_page(dfs_sector(ip->ind2), dfs_map, true)) return -K_EINVAL;
    }
    u32 ind = map2[first];
    if (swap_transfer_page(dfs_sector(ind), dfs_map, false)) return -K_EINVAL;
    u32 *map1 = (u32 *)dfs_map;
    if (!map1[second]) {
        if (!create) return 0;
        i64 b = dfs_alloc_block(false);
        if (b < 0) return b;
        map1[second] = (u32)b;
        if (swap_transfer_page(dfs_sector(ind), dfs_map, true)) return -K_EINVAL;
    }
    *out = map1[second];
    return 0;
}

static void dfs_free_blocks_of(u16 ino) {
    struct dfs_inode *ip = &inodes[ino];
    for (unsigned i = 0; i < DFS_DIRECT; ++i)
        if (ip->direct[i]) { dfs_free_block(ip->direct[i]); ip->direct[i] = 0; }
    if (ip->ind1) {
        if (!swap_transfer_page(dfs_sector(ip->ind1), dfs_map, false)) {
            u32 *map = (u32 *)dfs_map;
            for (unsigned i = 0; i < DFS_PTRS; ++i)
                if (map[i]) dfs_free_block(map[i]);
        }
        dfs_free_block(ip->ind1);
        ip->ind1 = 0;
    }
    if (ip->ind2) {
        if (!swap_transfer_page(dfs_sector(ip->ind2), dfs_map, false)) {
            u32 *map2 = (u32 *)dfs_map;
            for (unsigned i = 0; i < DFS_PTRS; ++i) {
                if (!map2[i]) continue;
                u32 ind = map2[i];
                if (!swap_transfer_page(dfs_sector(ind), dfs_map2, false)) {
                    u32 *map1 = (u32 *)dfs_map2;
                    for (unsigned j = 0; j < DFS_PTRS; ++j)
                        if (map1[j]) dfs_free_block(map1[j]);
                }
                dfs_free_block(ind);
            }
        }
        dfs_free_block(ip->ind2);
        ip->ind2 = 0;
    }
    ip->size = 0;
    dfs_sync_inode(ino);
}

static void dfs_free_inode(u16 ino) {
    dfs_free_blocks_of(ino);
    memset(&inodes[ino], 0, sizeof(inodes[ino]));
    open_count[ino] = 0;
    bit_clear(inode_bitmap, ino);
    dfs_sync_inode(ino);
    dfs_sync_ibitmap();
}

static i64 dfs_ino_read(u16 ino, usize offset, void *dst, usize len) {
    struct dfs_inode *ip = &inodes[ino];
    if (offset >= ip->size) return 0;
    if (len > ip->size - offset) len = ip->size - offset;
    u8 *out = dst;
    usize done = 0;
    while (done < len) {
        u32 logical = (u32)((offset + done) / PAGE_SIZE);
        usize within = (offset + done) % PAGE_SIZE;
        usize chunk = PAGE_SIZE - within;
        if (chunk > len - done) chunk = len - done;
        u32 block = 0;
        i64 rc = dfs_block(ino, logical, false, &block);
        if (rc) return done ? (i64)done : rc;
        if (!block) memset(out + done, 0, chunk);
        else {
            if (swap_transfer_page(dfs_sector(block), dfs_io, false))
                return done ? (i64)done : -K_EINVAL;
            memcpy(out + done, dfs_io + within, chunk);
        }
        done += chunk;
    }
    return (i64)done;
}

static void dfs_commit_size(u16 ino, usize end) {
    if (end > inodes[ino].size) inodes[ino].size = (u32)end;
    dfs_sync_inode(ino);
}

static i64 dfs_ino_write(u16 ino, usize offset, const void *src, usize len) {
    if (offset > 0xffffffffu || len > 0xffffffffu - offset) return -K_ENOSPC;
    const u8 *in = src;
    usize done = 0;
    while (done < len) {
        u32 logical = (u32)((offset + done) / PAGE_SIZE);
        usize within = (offset + done) % PAGE_SIZE;
        usize chunk = PAGE_SIZE - within;
        if (chunk > len - done) chunk = len - done;
        u32 block = 0;
        i64 rc = dfs_block(ino, logical, true, &block);
        if (rc) {
            if (done) dfs_commit_size(ino, offset + done);
            return done ? (i64)done : rc;
        }
        u64 sector = dfs_sector(block);
        if (!(within == 0 && chunk == PAGE_SIZE)) {
            if (swap_transfer_page(sector, dfs_io, false)) {
                if (done) dfs_commit_size(ino, offset + done);
                return done ? (i64)done : -K_EINVAL;
            }
        }
        memcpy(dfs_io + within, in + done, chunk);
        if (swap_transfer_page(sector, dfs_io, true)) {
            if (done) dfs_commit_size(ino, offset + done);
            return done ? (i64)done : -K_EINVAL;
        }
        done += chunk;
    }
    dfs_commit_size(ino, offset + done);
    return (i64)done;
}

static int dfs_child(u16 parent, const char *name, u16 *out) {
    for (u16 i = 1; i < DFS_INODES; ++i) {
        if (!(inodes[i].flags & DF_USED) || (inodes[i].flags & DF_DELETED)) continue;
        if (inodes[i].parent == parent && !strcmp((const char *)inodes[i].name, name)) {
            *out = i;
            return 0;
        }
    }
    return -K_ENOENT;
}

static int dfs_walk(const char *path, u16 *out) {
    if (!path || path[0] != '/' || !path[1]) return -K_EINVAL;
    u16 cur = 0;
    const char *p = path + 1;
    while (*p) {
        char seg[64];
        usize n = 0;
        while (*p && *p != '/') {
            if (n + 1 >= sizeof(seg)) return -K_EINVAL;
            seg[n++] = *p++;
        }
        seg[n] = 0;
        if (!n) return -K_EINVAL;
        u16 child;
        int rc = dfs_child(cur, seg, &child);
        if (rc) return rc;
        cur = child;
        if (*p == '/') {
            ++p;
            if (!*p) return -K_EINVAL;
        }
    }
    *out = cur;
    return 0;
}

static int dfs_parent_of(const char *path, u16 *parent, char *name, usize cap) {
    if (!path || path[0] != '/' || !path[1]) return -K_EINVAL;
    const char *last = 0;
    for (const char *p = path; *p; ++p) if (*p == '/') last = p;
    if (!last) return -K_EINVAL;
    usize plen = (usize)(last - path);
    if (plen == 0) *parent = 0;
    else {
        char pbuf[128];
        if (plen >= sizeof(pbuf)) return -K_EINVAL;
        memcpy(pbuf, path, plen);
        pbuf[plen] = 0;
        int rc = dfs_walk(pbuf, parent);
        if (rc) return rc;
    }
    const char *base = last + 1;
    usize n = strlen(base);
    if (!n || n + 1 > cap) return -K_EINVAL;
    memcpy(name, base, n + 1);
    if (!(inodes[*parent].flags & DF_DIR)) return -K_EINVAL;
    return 0;
}

static int dfs_alloc_inode(u16 parent, const char *name, u16 flags, u16 *out) {
    for (u16 i = 1; i < DFS_INODES; ++i) {
        if (bit_test(inode_bitmap, i)) continue;
        memset(&inodes[i], 0, sizeof(inodes[i]));
        inodes[i].parent = parent;
        inodes[i].flags = (u16)(DF_USED | flags);
        usize n = strlen(name);
        if (n + 1 > sizeof(inodes[i].name)) return -K_EINVAL;
        memcpy(inodes[i].name, name, n + 1);
        bit_set(inode_bitmap, i);
        if (dfs_sync_inode(i) || dfs_sync_ibitmap()) return -K_EINVAL;
        *out = i;
        return 0;
    }
    return -K_ENOSPC;
}

static int dfs_create(const char *path, u16 flags, u16 *out) {
    u16 parent;
    char name[64];
    int rc = dfs_parent_of(path, &parent, name, sizeof(name));
    if (rc) return rc;
    u16 existing;
    if (!dfs_child(parent, name, &existing)) return -K_EEXIST;
    return dfs_alloc_inode(parent, name, flags, out);
}

int dfs_open(const char *path, bool create, u32 flags, struct file_handle *file) {
    if (dfs_init()) return -K_EINVAL;
    if (!file) return -K_EINVAL;
    u16 ino;
    bool existed = false;
    int rc = dfs_walk(path, &ino);
    if (rc == -K_ENOENT) {
        if (!create) return -K_ENOENT;
        if (!dfs_free_blocks()) return -K_ENOSPC;
        rc = dfs_create(path, 0, &ino);
        if (rc) return rc;
    } else if (rc) return rc;
    else existed = true;
    if (inodes[ino].flags & DF_DIR) return -K_EINVAL;
    if (existed && (flags & DF_EXCL) && create) return -K_EEXIST;
    if (flags & DF_TRUNC) dfs_free_blocks_of(ino);
    if (open_count[ino] == 0xffff) return -K_ENOSPC;
    open_count[ino]++;
    *file = (struct file_handle){
        .node = (struct vnode *)(uptr)(ino + 1),
        .offset = (flags & DF_APPEND) ? inodes[ino].size : 0,
        .flags = flags,
        .ino = ino,
    };
    return 0;
}

int dfs_close(struct file_handle *file) {
    if (!file) return -K_EBADF;
    u16 ino = (u16)file->ino;
    if (ino < DFS_INODES && open_count[ino]) {
        open_count[ino]--;
        if ((inodes[ino].flags & DF_DELETED) && !open_count[ino]) dfs_free_inode(ino);
    }
    *file = (struct file_handle){0};
    return 0;
}

usize dfs_remaining(const struct file_handle *file) {
    if (!file || !file->node) return 0;
    u16 ino = (u16)file->ino;
    if (ino >= DFS_INODES) return 0;
    return file->offset < inodes[ino].size ? inodes[ino].size - file->offset : 0;
}

i64 dfs_read(struct file_handle *file, void *dst, usize len) {
    if (!file || !file->node) return -K_EBADF;
    u16 ino = (u16)file->ino;
    if (ino >= DFS_INODES || !(inodes[ino].flags & DF_USED)) return -K_EBADF;
    i64 rc = dfs_ino_read(ino, file->offset, dst, len);
    if (rc > 0) file->offset += (usize)rc;
    return rc;
}

i64 dfs_write(struct file_handle *file, const void *src, usize len) {
    if (!file || !file->node) return -K_EBADF;
    u16 ino = (u16)file->ino;
    if (ino >= DFS_INODES || !(inodes[ino].flags & DF_USED)) return -K_EBADF;
    if (file->flags & DF_APPEND) file->offset = inodes[ino].size;
    i64 rc = dfs_ino_write(ino, file->offset, src, len);
    if (rc > 0) file->offset += (usize)rc;
    return rc;
}

i64 dfs_seek(struct file_handle *file, i64 offset, u32 whence) {
    if (!file || !file->node) return -K_EBADF;
    u16 ino = (u16)file->ino;
    if (ino >= DFS_INODES) return -K_EBADF;
    i64 base;
    if (whence == 0) base = 0;
    else if (whence == 1) base = (i64)file->offset;
    else if (whence == 2) base = (i64)inodes[ino].size;
    else return -K_EINVAL;
    i64 next = base + offset;
    if (next < 0) return -K_EINVAL;
    file->offset = (usize)next;
    return next;
}

int dfs_mkdir(const char *path) {
    if (dfs_init()) return -K_EINVAL;
    u16 parent;
    char name[64];
    int rc = dfs_parent_of(path, &parent, name, sizeof(name));
    if (rc) return rc;
    u16 existing;
    if (!dfs_child(parent, name, &existing)) return -K_EEXIST;
    u16 ino;
    return dfs_alloc_inode(parent, name, DF_DIR, &ino);
}

static int dfs_has_children(u16 ino) {
    for (u16 i = 1; i < DFS_INODES; ++i)
        if ((inodes[i].flags & DF_USED) && !(inodes[i].flags & DF_DELETED) &&
            inodes[i].parent == ino) return 1;
    return 0;
}

int dfs_unlink(const char *path) {
    if (dfs_init()) return -K_EINVAL;
    u16 ino;
    int rc = dfs_walk(path, &ino);
    if (rc) return rc;
    if (!ino) return -K_EINVAL;
    if ((inodes[ino].flags & DF_DIR) && dfs_has_children(ino)) return -K_EINVAL;
    inodes[ino].flags |= DF_DELETED;
    dfs_sync_inode(ino);
    if (!open_count[ino]) dfs_free_inode(ino);
    return 0;
}

int dfs_rename(const char *old_path, const char *new_path) {
    if (dfs_init()) return -K_EINVAL;
    u16 old_ino;
    int rc = dfs_walk(old_path, &old_ino);
    if (rc) return rc;
    if (!old_ino) return -K_EINVAL;
    u16 parent;
    char name[64];
    rc = dfs_parent_of(new_path, &parent, name, sizeof(name));
    if (rc) return rc;
    if (parent == old_ino) return -K_EINVAL;
    if (inodes[old_ino].flags & DF_DIR) {
        u16 p = parent;
        while (p) {
            if (p == old_ino) return -K_EINVAL;
            p = inodes[p].parent;
        }
    }
    u16 existing;
    if (!dfs_child(parent, name, &existing)) return -K_EEXIST;
    inodes[old_ino].parent = parent;
    usize n = strlen(name);
    if (n + 1 > sizeof(inodes[old_ino].name)) return -K_EINVAL;
    memcpy(inodes[old_ino].name, name, n + 1);
    return dfs_sync_inode(old_ino);
}

int dfs_dirlist(const char *path) {
    if (dfs_init()) return -K_EINVAL;
    u16 ino;
    int rc = dfs_walk(path, &ino);
    if (rc) return rc;
    if (!(inodes[ino].flags & DF_DIR)) return -K_EINVAL;
    for (u16 i = 1; i < DFS_INODES; ++i)
        if ((inodes[i].flags & DF_USED) && !(inodes[i].flags & DF_DELETED) &&
            inodes[i].parent == ino)
            printk("%s\n", inodes[i].name);
    return 0;
}

int dfs_list(void) {
    if (dfs_init()) return -K_EINVAL;
    for (u16 i = 1; i < DFS_INODES; ++i)
        if ((inodes[i].flags & DF_USED) && !(inodes[i].flags & DF_DELETED) &&
            inodes[i].parent == 0)
            printk("/%s\n", inodes[i].name);
    return 0;
}

void dfs_info(void) {
    if (dfs_init()) { printk("[dfs] mount failed\n"); return; }
    u32 files = 0, dirs = 0;
    for (u16 i = 1; i < DFS_INODES; ++i) {
        if (!(inodes[i].flags & DF_USED)) continue;
        if (inodes[i].flags & DF_DIR) ++dirs; else ++files;
    }
    printk("[dfs] dynamic=1 data_start=%lu block_size=%lu blocks=%lu free=%lu files=%lu dirs=%lu inodes=%lu\n",
           (u64)DFS_DATA_START, (u64)PAGE_SIZE, (u64)dfs_blocks,
           (u64)dfs_free_blocks(), (u64)files, (u64)dirs, (u64)DFS_INODES);
    printk("[dfs] layout data_start=%lu block_size=%lu inode_count=%lu meta_start=%lu bitmap=%lu\n",
           (u64)DFS_DATA_START, (u64)PAGE_SIZE, (u64)DFS_INODES, dfs_meta, (u64)dfs_bs);
}
