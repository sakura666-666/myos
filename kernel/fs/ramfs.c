/* 提供文件查找、读写和持久化；用户按文件名访问的数据经过这里。
 *
 * 两层布局：
 *  - 0..95：原有 16 个 1 KiB 双 Bank 槽位，保留 CRC/恢复点/热读语义；
 *  - 16512 起：按需分配的动态文件区（4 KiB 块 + inode 位图 + 数据位图），
 *    第 17 个文件、或任一文件超过 1 KiB 时自动迁入。
 */

#include <console/printk.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/page.h>
#include <mm/vm.h>

/* ---------------- 原有 16 槽 1 KiB 层 ---------------- */

struct vnode {
    u64 generation;
    char path[32];
    usize size;
    u16 ino;
    u16 dynamic;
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
static int dyn_mount(void);

/* 从磁盘恢复 16 个固定槽。比较有效副本后，后续访问使用选定版本。 */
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
    if (dyn_mount()) return -K_EINVAL;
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

/* ---------------- 动态文件区：4 KiB 块、inode、位图 ---------------- */

#define DYN_DATA 16512UL
#define DYN_ITABLE_SECTORS 256
#define DYN_DTABLE_SECTORS 48
#define DYN_META_FIXED (2 + DYN_ITABLE_SECTORS + DYN_DTABLE_SECTORS)
#define DYN_INODES 768
#define DYN_BLOCKS_MAX 262144
#define DYN_PTRS 1024
#define DYN_MAGIC 0x4541535446533035UL

struct dyn_super {
    u64 magic;
    u32 version, block_size, data_start, data_blocks, inode_count, meta_start, bitmap_sectors;
    u8 padding[512 - 36];
};
_Static_assert(sizeof(struct dyn_super) == 512, "dynamic superblock");

struct dinode {
    u32 size;
    u32 direct[32];
    u32 ind1, ind2;
    u16 flags;
    u16 reserved;
    u8 padding[16];
};
_Static_assert(sizeof(struct dinode) == 160, "dynamic inode");

struct dentry {
    char name[28];
    u16 ino;
    u16 flags;
};
_Static_assert(sizeof(struct dentry) == 32, "dynamic dentry");

static struct dinode dinodes[DYN_INODES];
static struct dentry dentries[DYN_INODES];
static u8 inode_bitmap[512];
static u8 block_bitmap[DYN_BLOCKS_MAX / 8];
static struct vnode dyn_nodes[DYN_INODES];
static u8 dyn_io[PAGE_SIZE] __attribute__((aligned(8)));
static u8 dyn_map[PAGE_SIZE] __attribute__((aligned(8)));
static u8 dyn_map2[PAGE_SIZE] __attribute__((aligned(8)));
static bool dyn_mounted;
static u32 dyn_data_blocks;
static u64 dyn_data_start;
static u64 dyn_meta;
static u32 dyn_bs;
static u32 dyn_hint;

static u64 dyn_sector(u32 block) {
    return dyn_data_start + (u64)block * (PAGE_SIZE / 512);
}
static u64 dyn_itable(void) { return dyn_meta + 2 + dyn_bs; }
static u64 dyn_dtable(void) { return dyn_itable() + DYN_ITABLE_SECTORS; }

static bool bit_test(const u8 *map, u32 bit) {
    return (map[bit / 8] & (1U << (bit % 8))) != 0;
}
static void bit_set(u8 *map, u32 bit) {
    map[bit / 8] |= (u8)(1U << (bit % 8));
}
static void bit_clear(u8 *map, u32 bit) {
    map[bit / 8] &= (u8)~(1U << (bit % 8));
}

/* 8 个 160 B inode 压成 3 个 512 B 扇区，每个扇区 3 项。 */
static int dyn_sync_inode(u16 ino) {
    u8 buf[512] = {0};
    u32 base = (ino / 3) * 3;
    memcpy(buf, &dinodes[base], 3 * sizeof(struct dinode));
    return block_write(dyn_itable() + ino / 3, buf);
}
static int dyn_sync_dentry(u32 slot) {
    u8 buf[512];
    u32 base = (slot / 16) * 16;
    memcpy(buf, &dentries[base], sizeof(buf));
    return block_write(dyn_dtable() + slot / 16, buf);
}
static int dyn_sync_ibitmap(void) {
    return block_write(dyn_meta + 1, inode_bitmap);
}
static int dyn_sync_bbitmap(u32 block) {
    return block_write(dyn_meta + 2 + block / 4096,
                       block_bitmap + (block / 4096) * 512);
}

static int dyn_format(u32 blocks, u32 bs) {
    u32 meta_sectors = DYN_META_FIXED + bs;
    for (u64 sector = dyn_meta; sector < dyn_meta + meta_sectors; ) {
        u32 bytes = (u32)((dyn_meta + meta_sectors - sector) * 512);
        if (bytes > PAGE_BLOCK_SIZE) bytes = PAGE_BLOCK_SIZE;
        if (swap_zero_range(sector, bytes)) return -K_EINVAL;
        sector += bytes / 512;
    }
    memset(dinodes, 0, sizeof(dinodes));
    memset(dentries, 0, sizeof(dentries));
    memset(inode_bitmap, 0, sizeof(inode_bitmap));
    memset(block_bitmap, 0, sizeof(block_bitmap));
    bit_set(block_bitmap, 0);
    if (dyn_sync_bbitmap(0)) return -K_EINVAL;
    struct dyn_super sb = {
        .magic = DYN_MAGIC, .version = 1, .block_size = PAGE_SIZE,
        .data_start = DYN_DATA, .data_blocks = blocks, .inode_count = DYN_INODES,
        .meta_start = (u32)dyn_meta, .bitmap_sectors = bs,
    };
    return block_write(dyn_meta, &sb);
}

static int dyn_mount(void) {
    u64 capacity = data_capacity();
    u32 bs = 1, blocks = 0, meta_sectors = DYN_META_FIXED + 1;
    for (unsigned iter = 0; iter < 4; ++iter) {
        meta_sectors = DYN_META_FIXED + bs;
        if (capacity < DYN_DATA + meta_sectors + 8) return 0;
        u32 max_blocks = (u32)((capacity - DYN_DATA - meta_sectors) / (PAGE_SIZE / 512));
        blocks = max_blocks > DYN_BLOCKS_MAX ? DYN_BLOCKS_MAX : max_blocks;
        u32 need = (blocks + 4095) / 4096;
        if (!need) need = 1;
        if (need == bs) break;
        bs = need;
    }
    meta_sectors = DYN_META_FIXED + bs;
    u32 max_blocks = (u32)((capacity - DYN_DATA - meta_sectors) / (PAGE_SIZE / 512));
    dyn_bs = bs;
    dyn_meta = (blocks == max_blocks) ? capacity - meta_sectors
                                      : DYN_DATA + (u64)blocks * (PAGE_SIZE / 512);
    struct dyn_super sb;
    if (data_read(dyn_meta, &sb)) return -K_EINVAL;
    if (sb.magic != DYN_MAGIC || sb.version != 1 || sb.block_size != PAGE_SIZE ||
        sb.data_start != DYN_DATA || sb.data_blocks != blocks ||
        sb.inode_count != DYN_INODES || sb.meta_start != (u32)dyn_meta ||
        sb.bitmap_sectors != bs) {
        if (dyn_format(blocks, bs)) return -K_EINVAL;
    }
    dyn_data_blocks = blocks;
    dyn_data_start = DYN_DATA;
    dyn_hint = 0;
    if (data_read(dyn_meta + 1, inode_bitmap)) return -K_EINVAL;
    for (unsigned i = 0; i < bs; ++i)
        if (data_read(dyn_meta + 2 + i, block_bitmap + i * 512)) return -K_EINVAL;
    for (unsigned i = 0; i < DYN_ITABLE_SECTORS; ++i) {
        u8 buf[512];
        if (data_read(dyn_itable() + i, buf)) return -K_EINVAL;
        u32 left = DYN_INODES - i * 3;
        u32 count = left > 3 ? 3 : left;
        memcpy((u8 *)dinodes + i * 3 * sizeof(struct dinode), buf,
               count * sizeof(struct dinode));
    }
    for (unsigned i = 0; i < DYN_DTABLE_SECTORS; ++i)
        if (data_read(dyn_dtable() + i, (u8 *)dentries + i * 512)) return -K_EINVAL;
    if (!bit_test(block_bitmap, 0)) {
        bit_set(block_bitmap, 0);
        if (dyn_sync_bbitmap(0)) return -K_EINVAL;
    }
    dyn_hint = 1;
    dyn_mounted = true;
    return 0;
}

static i64 dyn_alloc_block(bool zero) {
    for (u32 n = 0; n < dyn_data_blocks; ++n) {
        u32 block = (dyn_hint + n) % dyn_data_blocks;
        if (bit_test(block_bitmap, block)) continue;
        bit_set(block_bitmap, block);
        if (dyn_sync_bbitmap(block)) return -K_EINVAL;
        dyn_hint = (block + 1) % dyn_data_blocks;
        if (zero && swap_zero_range(dyn_sector(block), PAGE_SIZE)) return -K_EINVAL;
        return block;
    }
    return -K_ENOSPC;
}

static void dyn_free_block(u32 block) {
    if (!block || block >= dyn_data_blocks) return;
    bit_clear(block_bitmap, block);
    dyn_sync_bbitmap(block);
    if (block < dyn_hint) dyn_hint = block;
}

static i64 dyn_block(u16 ino, u32 logical, bool create, u32 *out) {
    struct dinode *ip = &dinodes[ino];
    *out = 0;
    if (logical < 32) {
        if (!ip->direct[logical]) {
            if (!create) return 0;
            i64 block = dyn_alloc_block(false);
            if (block < 0) return block;
            ip->direct[logical] = (u32)block;
        }
        *out = ip->direct[logical];
        return 0;
    }
    logical -= 32;
    if (logical < DYN_PTRS) {
        if (!ip->ind1) {
            if (!create) return 0;
            i64 block = dyn_alloc_block(true);
            if (block < 0) return block;
            ip->ind1 = (u32)block;
        }
        if (swap_transfer_page(dyn_sector(ip->ind1), dyn_map, false)) return -K_EINVAL;
        u32 *map = (u32 *)dyn_map;
        if (!map[logical]) {
            if (!create) return 0;
            i64 block = dyn_alloc_block(false);
            if (block < 0) return block;
            map[logical] = (u32)block;
            if (swap_transfer_page(dyn_sector(ip->ind1), dyn_map, true)) return -K_EINVAL;
        }
        *out = map[logical];
        return 0;
    }
    logical -= DYN_PTRS;
    if (logical >= DYN_PTRS * DYN_PTRS) return -K_EINVAL;
    if (!ip->ind2) {
        if (!create) return 0;
        i64 block = dyn_alloc_block(true);
        if (block < 0) return block;
        ip->ind2 = (u32)block;
    }
    if (swap_transfer_page(dyn_sector(ip->ind2), dyn_map, false)) return -K_EINVAL;
    u32 *map2 = (u32 *)dyn_map;
    u32 first = logical / DYN_PTRS, second = logical % DYN_PTRS;
    if (!map2[first]) {
        if (!create) return 0;
        i64 block = dyn_alloc_block(true);
        if (block < 0) return block;
        map2[first] = (u32)block;
        if (swap_transfer_page(dyn_sector(ip->ind2), dyn_map, true)) return -K_EINVAL;
    }
    u32 ind = map2[first];
    if (swap_transfer_page(dyn_sector(ind), dyn_map, false)) return -K_EINVAL;
    u32 *map1 = (u32 *)dyn_map;
    if (!map1[second]) {
        if (!create) return 0;
        i64 block = dyn_alloc_block(false);
        if (block < 0) return block;
        map1[second] = (u32)block;
        if (swap_transfer_page(dyn_sector(ind), dyn_map, true)) return -K_EINVAL;
    }
    *out = map1[second];
    return 0;
}

static i64 dyn_read_bytes(u16 ino, usize offset, void *dst, usize len) {
    struct dinode *ip = &dinodes[ino];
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
        i64 rc = dyn_block(ino, logical, false, &block);
        if (rc) return done ? (i64)done : rc;
        if (!block) {
            memset(out + done, 0, chunk);
        } else {
            if (swap_transfer_page(dyn_sector(block), dyn_io, false))
                return done ? (i64)done : -K_EINVAL;
            memcpy(out + done, dyn_io + within, chunk);
        }
        done += chunk;
    }
    return (i64)done;
}

static i64 dyn_write_bytes(u16 ino, usize offset, const void *src, usize len) {
    struct dinode *ip = &dinodes[ino];
    if (offset > 0xffffffffu || len > 0xffffffffu - offset) return -K_ENOSPC;
    const u8 *in = src;
    usize done = 0;
    while (done < len) {
        u32 logical = (u32)((offset + done) / PAGE_SIZE);
        usize within = (offset + done) % PAGE_SIZE;
        usize chunk = PAGE_SIZE - within;
        if (chunk > len - done) chunk = len - done;
        u32 block = 0;
        i64 rc = dyn_block(ino, logical, true, &block);
        if (rc) return done ? (i64)done : rc;
        u64 sector = dyn_sector(block);
        if (!(within == 0 && chunk == PAGE_SIZE)) {
            if (swap_transfer_page(sector, dyn_io, false))
                return done ? (i64)done : -K_EINVAL;
        }
        memcpy(dyn_io + within, in + done, chunk);
        if (swap_transfer_page(sector, dyn_io, true))
            return done ? (i64)done : -K_EINVAL;
        done += chunk;
    }
    u32 size = (u32)(offset + done);
    if (size > ip->size) ip->size = size;
    if (dyn_sync_inode(ino)) return done ? (i64)done : -K_EINVAL;
    return (i64)done;
}

static void dyn_remove(u16 ino) {
    struct dinode *ip = &dinodes[ino];
    for (unsigned i = 0; i < 32; ++i)
        if (ip->direct[i]) dyn_free_block(ip->direct[i]);
    if (ip->ind1) {
        if (!swap_transfer_page(dyn_sector(ip->ind1), dyn_map, false)) {
            u32 *map = (u32 *)dyn_map;
            for (unsigned i = 0; i < DYN_PTRS; ++i)
                if (map[i]) dyn_free_block(map[i]);
        }
        dyn_free_block(ip->ind1);
    }
    if (ip->ind2) {
        if (!swap_transfer_page(dyn_sector(ip->ind2), dyn_map, false)) {
            u32 *map2 = (u32 *)dyn_map;
            for (unsigned i = 0; i < DYN_PTRS; ++i) {
                if (!map2[i]) continue;
                u32 ind = map2[i];
                if (!swap_transfer_page(dyn_sector(ind), dyn_map2, false)) {
                    u32 *map1 = (u32 *)dyn_map2;
                    for (unsigned j = 0; j < DYN_PTRS; ++j)
                        if (map1[j]) dyn_free_block(map1[j]);
                }
                dyn_free_block(ind);
            }
        }
        dyn_free_block(ip->ind2);
    }
    for (unsigned i = 0; i < DYN_INODES; ++i)
        if (dentries[i].flags && dentries[i].ino == ino) {
            memset(&dentries[i], 0, sizeof(dentries[i]));
            dyn_sync_dentry(i);
        }
    bit_clear(inode_bitmap, ino);
    memset(ip, 0, sizeof(*ip));
    dyn_sync_inode(ino);
    dyn_sync_ibitmap();
}

static int dyn_lookup_name(const char *path, u16 *ino) {
    if (!dyn_mounted) return -K_ENOENT;
    for (unsigned i = 0; i < DYN_INODES; ++i)
        if (dentries[i].flags && !strcmp(path, dentries[i].name)) {
            *ino = dentries[i].ino;
            return 0;
        }
    return -K_ENOENT;
}

static struct vnode *dyn_vnode(u16 ino) {
    struct vnode *v = &dyn_nodes[ino];
    v->dynamic = 1;
    v->ino = ino;
    v->size = dinodes[ino].size;
    return v;
}

static int dyn_create_name(const char *path, u16 *ino_out) {
    if (!dyn_mounted) return -K_ENOSPC;
    usize len = strlen(path);
    if (len >= sizeof(dentries[0].name)) return -K_EINVAL;
    u16 existing;
    if (dyn_lookup_name(path, &existing) == 0) return -K_EEXIST;
    i64 ino = -1;
    for (unsigned i = 0; i < DYN_INODES; ++i)
        if (!bit_test(inode_bitmap, i)) { ino = i; break; }
    if (ino < 0) return -K_ENOSPC;
    u32 slot = DYN_INODES;
    for (unsigned i = 0; i < DYN_INODES; ++i)
        if (!dentries[i].flags) { slot = i; break; }
    if (slot == DYN_INODES) return -K_ENOSPC;
    memset(&dinodes[ino], 0, sizeof(dinodes[ino]));
    dinodes[ino].flags = 1;
    memset(&dentries[slot], 0, sizeof(dentries[slot]));
    memcpy(dentries[slot].name, path, len + 1);
    dentries[slot].ino = (u16)ino;
    dentries[slot].flags = 1;
    bit_set(inode_bitmap, (u32)ino);
    if (dyn_sync_inode((u16)ino) || dyn_sync_dentry(slot) || dyn_sync_ibitmap())
        return -K_EINVAL;
    *ino_out = (u16)ino;
    return 0;
}

static void legacy_clear(struct vnode *v) {
    unsigned slot = (unsigned)(v - nodes);
    static const struct record zero;
    block_write(slot * 6, &zero);
    block_write(slot * 6 + 3, &zero);
    memset(v, 0, sizeof(*v));
}

static int legacy_migrate(struct vnode *v) {
    u16 ino;
    int rc = dyn_create_name(v->path, &ino);
    if (rc) return rc;
    i64 written = dyn_write_bytes(ino, 0, v->data, v->size);
    if (written < 0 || (usize)written != v->size) {
        dyn_remove(ino);
        return -K_ENOSPC;
    }
    legacy_clear(v);
    v->dynamic = 1;
    v->ino = ino;
    v->size = dinodes[ino].size;
    return 0;
}

/* ---------------- 统一查找、读写 ---------------- */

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
    u16 ino;
    if (dyn_lookup_name(path, &ino) == 0) {
        *result = dyn_vnode(ino);
        return 0;
    }
    /* An unknown name may belong to an unreadable legacy slot. */
    if (unreadable_slots) return -K_EINVAL;
    if (!create) return -K_ENOENT;
    if (empty) {
        struct vnode created = {0};
        memcpy(created.path, path, len + 1);
        if (persist(empty, &created)) return -K_EINVAL;
        *result = empty;
        return 0;
    }
    int rc = dyn_create_name(path, &ino);
    if (rc) return rc;
    *result = dyn_vnode(ino);
    return 0;
}

usize file_remaining(const struct file_handle *f) {
    return f->offset < f->node->size ? f->node->size - f->offset : 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node) return -K_EBADF;
    if (f->node->dynamic) {
        i64 rc = dyn_read_bytes(f->node->ino, f->offset, dst, len);
        if (rc > 0) f->offset += (usize)rc;
        return rc;
    }
    usize left = file_remaining(f);
    if (!left) return 0;
    if (len > left) len = left;
    memcpy(dst, f->node->data + f->offset, len);
    f->offset += len;
    return len;
}

i64 file_write(struct file_handle *f, const void *src, usize len) {
    if (!f || !f->node) return -K_EBADF;
    if (f->node->dynamic) {
        i64 rc = dyn_write_bytes(f->node->ino, f->offset, src, len);
        if (rc > 0) {
            f->node->size = dinodes[f->node->ino].size;
            f->offset += (usize)rc;
        }
        return rc;
    }
    if (len > sizeof(f->node->data) - f->offset) {
        if (legacy_migrate(f->node)) return -K_ENOSPC;
        return file_write(f, src, len);
    }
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
    if (dyn_mounted)
        for (unsigned i=0;i<DYN_INODES;++i)
            if (dentries[i].flags) printk("%s\n",dentries[i].name);
    return 0;
}

void vfs_info(void) {
    if (vfs_init()) {
        printk("[fs] mount failed\n");
        return;
    }
    u64 free_blocks = 0;
    for (u32 i = 0; i < dyn_data_blocks; ++i)
        if (!bit_test(block_bitmap, i)) ++free_blocks;
    u32 files = 0;
    for (unsigned i = 0; i < 16; ++i) if (nodes[i].path[0]) ++files;
    for (unsigned i = 0; i < DYN_INODES; ++i) if (dentries[i].flags) ++files;
    printk("[fs] dynamic=%u blocks=%lu free=%lu files=%lu inodes=%lu\n",
           dyn_mounted ? 1u : 0u, (u64)dyn_data_blocks, free_blocks,
           (u64)files, (u64)DYN_INODES);
    printk("[fs] layout data_start=%lu block_size=%lu inode_count=%lu meta_start=%lu\n",
           (u64)dyn_data_start, (u64)PAGE_SIZE, (u64)DYN_INODES, dyn_meta);
}

int vfs_open(const char *path, struct vnode **result) { return open_node(path,result,true); }
int vfs_lookup(const char *path, struct vnode **result) { return open_node(path,result,false); }

/* ---------------- 恢复点：仍使用 96..101 的 1 KiB 快照 ---------------- */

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

static int read_prefix(struct vnode *node, u8 *buf, usize len) {
    memset(buf, 0, len);
    if (node->size < len) len = node->size;
    struct file_handle f = {.node = node, .offset = 0};
    i64 rc = file_read(&f, buf, len);
    return rc < 0 ? (int)rc : 0;
}

static int set_file(struct vnode *node, const u8 *data, usize size) {
    if (node->dynamic) {
        dinodes[node->ino].size = 0;
        dyn_sync_inode(node->ino);
        i64 rc = dyn_write_bytes(node->ino, 0, data, size);
        if (rc < 0 || (usize)rc != size) return -K_EINVAL;
        node->size = dinodes[node->ino].size;
        return 0;
    }
    struct vnode next = *node;
    memset(next.data, 0, sizeof(next.data));
    if (size > sizeof(next.data)) return -K_EINVAL;
    memcpy(next.data, data, size);
    next.size = size;
    return persist(node, &next);
}

int vfs_checkpoint(const char *path) {
    struct vnode *node;
    int rc = vfs_lookup(path, &node);
    if (rc) return rc;
    if (node->size > 1024) return -K_EINVAL;
    struct point p = {0};
    rc = read_point(&p, NULL, NULL);
    if (rc && rc != -K_ENOENT) return rc;
    u64 generation = p.header.generation + 1;
    if (!generation) return -K_EINVAL;
    p.header = (struct point_header){.magic = POINT_MAGIC, .generation = generation,
                                     .size = node->size};
    usize path_len = strlen(path);
    if (path_len >= sizeof(p.header.path)) return -K_EINVAL;
    memcpy(p.header.path, path, path_len + 1);
    if (read_prefix(node, p.data, sizeof(p.data))) return -K_EINVAL;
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
    struct vnode *node;
    if (destination) {
        rc = vfs_lookup(path, &node);
        if (!rc) return -K_EEXIST;
        if (rc != -K_ENOENT) return rc;
        rc = vfs_open(path, &node);
        if (rc) return rc;
    } else {
        rc = vfs_lookup(path, &node);
        if (rc) return rc;
    }
    return set_file(node, p.data, p.header.size);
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
    u8 current[1024], next[1024];
    if (read_prefix(live, current, sizeof(current))) return -K_EINVAL;
    memcpy(next, current, sizeof(next));
    bool changed = false;
    for (usize i = 0; i < live->size; ++i) {
        if (before.data[i] == after.data[i] || current[i] == before.data[i]) continue;
        if (current[i] != after.data[i]) return -K_EAGAIN;
        next[i] = before.data[i];
        changed = true;
    }
    return changed ? set_file(live, next, sizeof(next)) : 0;
}
