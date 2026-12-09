/* 数据盘文件系统：按需分配块，容量跟随设备可用空间，不写死文件数、文件大小或区块上限。
 *
 * 空间布局（扇区 512 B，数据块 4 KiB = 8 扇区，与换页共用一个整页传输路径）：
 *   [96, 102)         恢复点（2 个 Bank × 3 扇区，每份 ≤ 1 KiB，沿用原布局）
 *   [128, 16512)      换页区（见 SWAP_SECTOR，由进程/换页子系统决定）
 *   [16512, 设备容量) 本文件系统：超级块 2 扇区 + inode 表 + 数据块
 *   唯一例外是扇区 65535 带 `EASTOS-DISKBENCH-SCRATCH-V1` 签名的 64 MiB 裸盘基准镜像：
 *   [65535, 131072) 保留给带签名的裸盘压测，文件区上界退到 65536。其它任何容量的数据盘
 *   （包括没有签名的普通 64 MiB 盘）都一直用到容量末尾。
 *
 * 与旧实现的区别：
 *   1. 文件数量按容量折算（每 4 个数据块配 1 个 inode，上限由静态元数据区 1 MiB 决定）；
 *   2. 文件数据以 4 KiB 块按需分配，最多 56 段 extent，写多少占多少；
 *   3. 空闲块位图不落盘，挂载时由 inode 的 extent 重建，杜绝位图与元数据不一致；
 *   4. 每个 inode 有奇偶两个 Bank：新增/改写块先落到新块，再发布元数据，
 *      崩溃时回退到另一个 Bank 的 extent 列表，旧版本数据仍然完整可读；
 *   5. 块缓存固定 256 行 × 4 KiB = 1 MiB 上限，文件数据不经内核大数组常驻。
 */

#include <console/printk.h>
#include <compat/stubs.h>
#include <drivers/block/disk_bench.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/page.h>
#include <mm/vm.h>
#include <proc/process.h>

#define FS_BASE            SWAP_SECTOR(USER_TASK_LIMIT, 0) /* 换页区结束后的第一个扇区 */
#define FS_BLOCK_SECTORS   8UL                             /* 4 KiB / 512 B */
#define FS_BLOCK_BYTES     4096UL
#define FS_EXTENTS         56
#define FS_INODE_MAX       2048                            /* 静态 inode 表 = 1 MiB */
#define FS_BLOCK_MAX       2097152UL                       /* 位图 256 KiB，覆盖 8 GiB 数据区 */
#define FS_CACHE_LINES     256                             /* 固定 1 MiB 块缓存 */
#define FS_RETIRED_MAX     16
#define FS_VERSION         2U
#define FS_SB_MAGIC        0x4541535446533032UL /* "EASTFS02" */
#define FS_NODE_MAGIC      0x45415354494e3033UL /* "EASTIN03" */
#define FS_USED            1U

_Static_assert(FS_BASE == 16512, "文件区必须紧接换页区");
_Static_assert(FS_BLOCK_BYTES == FS_BLOCK_SECTORS * 512, "块大小必须与扇区数一致");
_Static_assert(FS_BLOCK_BYTES == 4096, "块缓存与换页共用 4 KiB 整页传输");
_Static_assert(FS_CACHE_LINES * FS_BLOCK_BYTES <= 2UL * 1024 * 1024, "块缓存必须有固定上限");
_Static_assert(FS_BLOCK_MAX <= 0xffffffffUL / FS_BLOCK_SECTORS, "块号不得溢出 u32 扇区号");

/* 一段逻辑连续的数据块。 */
struct extent {
    u32 start, count;
};

/* inode 的落盘格式，两个 Bank 各 512 B，内容布局完全一致。 */
struct vnode {
    u64 magic;
    u64 generation;
    u32 size;
    u32 flags;
    char name[32];
    u16 extents;
    u16 reserved;
    struct extent ext[FS_EXTENTS];
    u32 crc;
};
_Static_assert(sizeof(struct vnode) == 512, "inode 必须正好占一个扇区");

struct superblock {
    u64 magic;
    u64 generation;
    u32 version;
    u32 block_count;
    u32 inode_count;
    u32 inode_start;
    u32 data_start;
    u32 block_sectors;
    u32 crc;
    u8 padding[512 - 44];
};
_Static_assert(sizeof(struct superblock) == 512, "超级块必须正好占一个扇区");

static struct vnode nodes[FS_INODE_MAX];
static u8 block_map[FS_BLOCK_MAX / 8];
static u32 fs_blocks, fs_inodes, fs_inode_start, fs_data_start;
static u32 fs_free, alloc_hint;
static bool mounted, unreadable;

/* 两代之前被替换掉的块：等下一个 generation 落盘后再真正释放。 */
static u32 retired[FS_INODE_MAX][FS_RETIRED_MAX];
static u8 retired_count[FS_INODE_MAX];

/* 写穿式直映块缓存：文件读写不必每次重新发起设备事务。 */
static u32 cache_tag[FS_CACHE_LINES];
static bool cache_valid[FS_CACHE_LINES];
static u8 cache_data[FS_CACHE_LINES][FS_BLOCK_BYTES];
static u8 page_io[FS_BLOCK_BYTES] __attribute__((aligned(8)));
static u8 mount_io[PAGE_BLOCK_SIZE] __attribute__((aligned(8)));

static u32 crc_bytes(u32 crc, const u8 *data, usize length) {
    while (length--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((0U - (crc & 1U)) & 0xedb88320U);
    }
    return crc;
}

static u32 node_crc(const struct vnode *node) {
    u32 crc = crc_bytes(~0U, (const u8 *)node, __builtin_offsetof(struct vnode, crc));
    return ~crc;
}

static u32 super_crc(const struct superblock *super) {
    u32 crc = crc_bytes(~0U, (const u8 *)super, __builtin_offsetof(struct superblock, crc));
    return ~crc;
}

static bool bit_test(const u8 *map, u32 bit) {
    return (map[bit / 8] >> (bit % 8)) & 1U;
}

static void bit_set(u8 *map, u32 bit) { map[bit / 8] |= (u8)(1U << (bit % 8)); }
static void bit_clear(u8 *map, u32 bit) { map[bit / 8] &= (u8)~(1U << (bit % 8)); }

static u64 block_sector(u32 block) {
    return (u64)fs_data_start + (u64)block * FS_BLOCK_SECTORS;
}

/* 取一块可读缓冲；未命中时一次 4 KiB 整页读入。 */
static u8 *cache_fetch(u32 block) {
    u32 line = block % FS_CACHE_LINES;
    if (cache_valid[line] && cache_tag[line] == block) return cache_data[line];
    cache_valid[line] = false;
    if (data_transfer_page(block_sector(block), cache_data[line], false)) return NULL;
    cache_tag[line] = block;
    cache_valid[line] = true;
    return cache_data[line];
}

/* 新块整块清零后再交给调用者：块里永远不会有上一位使用者的残留内容。 */
static u8 *cache_take(u32 block) {
    u32 line = block % FS_CACHE_LINES;
    cache_tag[line] = block;
    cache_valid[line] = true;
    memset(cache_data[line], 0, FS_BLOCK_BYTES);
    return cache_data[line];
}

/* 一次设备事务提交整块（4 KiB），不会出现只写半个块的情况。 */
static int cache_flush(u32 block) {
    u32 line = block % FS_CACHE_LINES;
    if (!cache_valid[line] || cache_tag[line] != block) return -K_EINVAL;
    return data_transfer_page(block_sector(block), cache_data[line], true) ? -K_EINVAL : 0;
}

/* 统一的块写入口：新块先整块清零，改动多少字节都整块提交。 */
static int block_write_chunk(u32 block, usize within, const void *src, usize len, bool fresh) {
    if (within > FS_BLOCK_BYTES || len > FS_BLOCK_BYTES - within) return -K_EINVAL;
    u8 *buffer = fresh ? cache_take(block) : cache_fetch(block);
    if (!buffer) return -K_EINVAL;
    memcpy(buffer + within, src, len);
    return cache_flush(block);
}

static u32 logical_blocks(const struct vnode *node) {
    u32 total = 0;
    for (u32 i = 0; i < node->extents; ++i) total += node->ext[i].count;
    return total;
}

static u32 map_block(const struct vnode *node, u32 logical) {
    u32 base = 0;
    for (u32 i = 0; i < node->extents; ++i) {
        if (logical < base + node->ext[i].count) return node->ext[i].start + (logical - base);
        base += node->ext[i].count;
    }
    return 0;
}

static i64 alloc_block(u32 prefer) {
    if (prefer && prefer < fs_blocks && !bit_test(block_map, prefer)) {
        bit_set(block_map, prefer);
        --fs_free;
        return (i64)prefer;
    }
    for (u32 n = 0; n < fs_blocks; ++n) {
        u32 block = alloc_hint + n;
        if (block >= fs_blocks) block -= fs_blocks;
        if (bit_test(block_map, block)) continue;
        bit_set(block_map, block);
        --fs_free;
        alloc_hint = block + 1 < fs_blocks ? block + 1 : 0;
        return (i64)block;
    }
    return -K_ENOSPC;
}

static void free_block(u32 block) {
    /* 0 号块保留为"无块"哨兵，任何 extent 都不会引用它。 */
    if (!block || block >= fs_blocks || !bit_test(block_map, block)) return;
    bit_clear(block_map, block);
    ++fs_free;
    if (block < alloc_hint) alloc_hint = block;
}

static void free_extents(struct vnode *node) {
    for (u32 i = 0; i < node->extents; ++i)
        for (u32 n = 0; n < node->ext[i].count; ++n) free_block(node->ext[i].start + n);
    node->extents = 0;
}

/* 在文件末尾追加一个数据块；正常顺序写只会延长最后一个 extent。 */
static i64 append_block(struct vnode *node, u32 logical) {
    if (logical != logical_blocks(node)) return -K_EINVAL;
    u32 prefer = 0;
    u32 count = logical_blocks(node);
    if (count) {
        u32 previous = map_block(node, count - 1);
        if (previous + 1 < fs_blocks) prefer = previous + 1;
    }
    i64 block = alloc_block(prefer);
    if (block < 0) return block;
    u32 index = node->extents;
    if (index && node->ext[index - 1].start + node->ext[index - 1].count == (u32)block)
        ++node->ext[index - 1].count;
    else if (index < FS_EXTENTS)
        node->ext[node->extents++] = (struct extent){(u32)block, 1};
    else {
        free_block((u32)block);
        return -K_ENOSPC;
    }
    return block;
}

/* 把某个逻辑块改指向新块；必要时把原 extent 一分为三。 */
static int replace_block(struct vnode *node, u32 logical, u32 block) {
    u32 base = 0;
    for (u32 i = 0; i < node->extents; ++i) {
        u32 start = node->ext[i].start, count = node->ext[i].count;
        if (logical >= base + count) {
            base += count;
            continue;
        }
        u32 offset = logical - base;
        if (count == 1) {
            node->ext[i].start = block;
            return 0;
        }
        u32 extra = (offset ? 1U : 0U) + (offset + 1 < count ? 1U : 0U);
        if (node->extents + extra > FS_EXTENTS) return -K_ENOSPC;
        for (u32 j = node->extents; j > i; --j) node->ext[j - 1 + extra] = node->ext[j - 1];
        u32 k = i;
        if (offset) node->ext[k++] = (struct extent){start, offset};
        node->ext[k++] = (struct extent){block, 1};
        if (offset + 1 < count) node->ext[k] = (struct extent){start + offset + 1, count - offset - 1};
        node->extents += extra;
        return 0;
    }
    return -K_ENOSPC;
}

/* 撤销刚刚追加的块：块写失败时必须把 extent 和位图一起回滚，不能留下悬空引用。 */
static void revert_append(struct vnode *node, u32 block) {
    u32 index = node->extents;
    if (!index) {
        free_block(block);
        return;
    }
    if (node->ext[index - 1].count > 1) --node->ext[index - 1].count;
    else --node->extents;
    free_block(block);
}

/* 发布新元数据。retired 是本代被替换掉的旧块，留到下一次发布后再释放。 */
static int publish_ex(struct vnode *slot, struct vnode *next, const u32 *old, u32 old_count,
                      bool force) {
    u32 index = (u32)(slot - nodes);
    if (index >= fs_inodes) return -K_EINVAL;
    struct vnode previous = *slot;
    u64 generation = slot->generation + 1;
    if (!generation) generation = 1;
    next->magic = FS_NODE_MAGIC;
    next->generation = generation;
    next->crc = node_crc(next);
    u64 sector = (u64)fs_inode_start + (u64)index * 2 + (generation % 2);
    if (block_write(sector, next)) return -K_EINVAL;
    *slot = *next;
    /* 上一个 generation 的旧块现在已无可回退引用，可以释放。 */
    for (u32 i = 0; i < retired_count[index]; ++i) free_block(retired[index][i]);
    retired_count[index] = 0;
    if (force) {
        /* 整文件重写：另一个 Bank 的 extent 将悬空，抹掉它并立即回收旧版本。 */
        static const u8 empty[512];
        u64 other = (u64)fs_inode_start + (u64)index * 2 + ((generation + 1) % 2);
        if (block_write(other, empty)) return -K_EINVAL;
        free_extents(&previous);
        return 0;
    }
    for (u32 i = 0; i < old_count && i < FS_RETIRED_MAX; ++i)
        retired[index][i] = old[i];
    retired_count[index] = (u8)(old_count < FS_RETIRED_MAX ? old_count : FS_RETIRED_MAX);
    return 0;
}

static int publish(struct vnode *slot, struct vnode *next) {
    return publish_ex(slot, next, NULL, 0, false);
}

static bool node_valid(const struct vnode *node, unsigned bank) {
    if (node->magic != FS_NODE_MAGIC || !node->generation ||
        (node->generation & 1U) != bank) return false;
    if (node->extents > FS_EXTENTS) return false;
    u32 total = 0;
    for (u32 i = 0; i < node->extents; ++i) {
        if (!node->ext[i].count || node->ext[i].start >= fs_blocks ||
            node->ext[i].count > fs_blocks - node->ext[i].start) return false;
        total += node->ext[i].count;
    }
    if (node->size > (u64)total * FS_BLOCK_BYTES) return false;
    return node->crc == node_crc(node);
}

/* 只有真正的裸盘基准镜像需要让出尾部的签名压测区：它恰好 64 MiB，且扇区 65535 带签名。
 * 普通 64 MiB 数据盘没有签名，仍然按整盘容量规划。 */
static bool bench_signature_present(u64 capacity) {
    static const char marker[] = "EASTOS-DISKBENCH-SCRATCH-V1";
    u8 sector[512];
    if (capacity != DISKBENCH_CAPACITY) return false;
    if (data_read(DISKBENCH_FIRST - 1, sector)) return true; /* 读不出来就保守让路 */
    return !memcmp(sector, marker, sizeof(marker) - 1);
}

/* inode 表容量按数据盘大小折算：每 4 个数据块配 1 个 inode，总量受 1 MiB 静态元数据区限制。
 * 数据区上界默认就是设备容量；只有带签名的裸盘基准镜像要为压测区 [65535, 131072) 让路。 */
static void geometry(u64 capacity) {
    fs_blocks = 0;
    if (capacity <= (u64)FS_BASE + 2 + 64 * FS_BLOCK_SECTORS) return;
    u64 end = bench_signature_present(capacity) ? (u64)DISKBENCH_FIRST : capacity;
    if (end > (u64)FS_BASE + 0xffffffffULL) end = (u64)FS_BASE + 0xffffffffULL;
    u32 sectors = (u32)(end - FS_BASE);
    u32 blocks = (sectors - 2) / FS_BLOCK_SECTORS;
    for (unsigned iter = 0; iter < 8; ++iter) {
        u32 inodes = blocks / 4;
        if (inodes > FS_INODE_MAX) inodes = FS_INODE_MAX;
        if (inodes < 64) inodes = 64;
        u32 used = 2 + inodes * 2;
        if (used + 64 > sectors) return;
        u32 next = (sectors - used) / FS_BLOCK_SECTORS;
        if (next == blocks) break;
        blocks = next;
    }
    u32 inodes = blocks / 4;
    if (inodes > FS_INODE_MAX) inodes = FS_INODE_MAX;
    if (inodes < 64) inodes = 64;
    fs_inode_start = (u32)FS_BASE + 2;
    fs_inodes = inodes;
    fs_data_start = fs_inode_start + inodes * 2;
    fs_blocks = (u32)(end - fs_data_start) / FS_BLOCK_SECTORS;
    if (fs_blocks > FS_BLOCK_MAX) fs_blocks = FS_BLOCK_MAX;
}

static int read_super(unsigned copy, struct superblock *super) {
    if (data_read(FS_BASE + copy, super)) return -K_EINVAL;
    if (super->magic != FS_SB_MAGIC || super->version != FS_VERSION) return -K_ENOENT;
    if (super->crc != super_crc(super)) return -K_EINVAL;
    if (super->block_count != fs_blocks || super->inode_count != fs_inodes ||
        super->inode_start != fs_inode_start || super->data_start != fs_data_start ||
        super->block_sectors != FS_BLOCK_SECTORS) return -K_EINVAL;
    return 0;
}

/* 空盘或旧格式盘：写两份超级块；inode 区保持原样，避免误删仍然有效的 inode。 */
static int format(void) {
    struct superblock current = {
        .magic = FS_SB_MAGIC,
        .generation = 2,
        .version = FS_VERSION,
        .block_count = fs_blocks,
        .inode_count = fs_inodes,
        .inode_start = fs_inode_start,
        .data_start = fs_data_start,
        .block_sectors = (u32)FS_BLOCK_SECTORS,
    };
    current.crc = super_crc(&current);
    struct superblock older = current;
    older.generation = 1;
    older.crc = super_crc(&older);
    if (block_write(FS_BASE, &older) || block_write(FS_BASE + 1, &current)) return -K_EINVAL;
    printk("[fs] formatted: device=%lu MiB, data=%lu blocks x %lu B = %lu MiB, inodes=%lu\n",
           (u64)data_capacity() * 512 / (1024 * 1024), (u64)fs_blocks, (u64)FS_BLOCK_BYTES,
           (u64)fs_blocks * FS_BLOCK_BYTES / (1024 * 1024), (u64)fs_inodes);
    return 0;
}

/* 挂载：读 inode 表，按 extent 重建空闲块位图。 */
static int load_inodes(void) {
    static const struct vnode empty;
    memset(nodes, 0, sizeof(nodes));
    memset(retired_count, 0, sizeof(retired_count));
    memset(block_map, 0, sizeof(block_map));
    fs_free = fs_blocks - 1;
    alloc_hint = 1;
    bit_set(block_map, 0); /* 0 号块保留为"无块"哨兵 */
    unreadable = false;
    for (u32 base = 0; base < fs_inodes; base += 64) {
        u32 count = fs_inodes - base;
        if (count > 64) count = 64;
        if (swap_read_block((u64)fs_inode_start + (u64)base * 2, mount_io)) return -K_EINVAL;
        for (u32 i = 0; i < count; ++i) {
            struct vnode candidate, best;
            bool occupied = false;
            best = empty;
            for (unsigned bank = 0; bank < 2; ++bank) {
                memcpy(&candidate, mount_io + (usize)i * 1024 + bank * 512, sizeof(candidate));
                if (memcmp(&candidate, &empty, sizeof(candidate))) occupied = true;
                if (!node_valid(&candidate, bank)) continue;
                if (candidate.generation <= best.generation) continue;
                best = candidate;
            }
            if (!(best.flags & FS_USED)) {
                /* 有内容却没有任何有效 Bank：保守地认为这个槽可能藏着文件。 */
                if (occupied) unreadable = true;
                continue;
            }
            nodes[base + i] = best;
            for (u32 e = 0; e < best.extents; ++e)
                for (u32 n = 0; n < best.ext[e].count; ++n) {
                    u32 block = best.ext[e].start + n;
                    if (bit_test(block_map, block)) continue;
                    bit_set(block_map, block);
                    --fs_free;
                }
        }
    }
    return 0;
}

int vfs_init(void) {
    if (mounted) return 0;
    u64 capacity = data_capacity();
    if (!capacity) return -K_EINVAL;
    geometry(capacity);
    if (fs_blocks < 32 || fs_inodes < 8) return -K_EINVAL;
    struct superblock newer, older;
    int a = read_super(0, &newer);
    int b = read_super(1, &older);
    if (a && b && format()) return -K_EINVAL;
    if (load_inodes()) return -K_EINVAL;
    mounted = true;
    return 0;
}

/* 统一处理按名查找和创建，调用者通过 create 决定缺失文件的行为。 */
static int open_node(const char *path, struct vnode **result, bool create) {
    if (vfs_init()) return -K_EINVAL;
    if (!result) return -K_EINVAL;
    *result = NULL;
    if (!path || path[0] != '/') return -K_EINVAL;
    usize length = strlen(path);
    if (length < 2 || length > sizeof(nodes[0].name)) return -K_EINVAL;
    for (usize i = 1; i < length; ++i)
        if (path[i] == '/') return -K_EINVAL;
    for (u32 i = 0; i < fs_inodes; ++i) {
        if (!(nodes[i].flags & FS_USED)) continue;
        if (!strcmp(nodes[i].name, path + 1)) {
            *result = &nodes[i];
            return 0;
        }
    }
    /* 有坏槽时不敢断定名字不存在，也不覆盖可能属于它的数据。 */
    if (unreadable) return -K_EINVAL;
    if (!create) return -K_ENOENT;
    for (u32 i = 0; i < fs_inodes; ++i) {
        if (nodes[i].flags & FS_USED) continue;
        struct vnode fresh;
        memset(&fresh, 0, sizeof(fresh));
        fresh.flags = FS_USED;
        memcpy(fresh.name, path + 1, length);
        if (publish(&nodes[i], &fresh)) return -K_EINVAL;
        *result = &nodes[i];
        return 0;
    }
    return -K_ENOSPC;
}

usize file_remaining(const struct file_handle *f) {
    return f->offset < f->node->size ? f->node->size - f->offset : 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node || !(f->node->flags & FS_USED)) return -K_EBADF;
    struct vnode *node = f->node;
    if (f->offset >= node->size) return 0;
    usize left = node->size - f->offset;
    if (len > left) len = left;
    u8 *out = dst;
    usize done = 0;
    while (done < len) {
        u32 logical = (u32)((f->offset + done) / FS_BLOCK_BYTES);
        usize within = (f->offset + done) % FS_BLOCK_BYTES;
        usize chunk = FS_BLOCK_BYTES - within;
        if (chunk > len - done) chunk = len - done;
        u32 block = map_block(node, logical);
        if (!block) {
            memset(out + done, 0, chunk);
        } else {
            const u8 *buffer = cache_fetch(block);
            if (!buffer) return done ? (i64)done : -K_EINVAL;
            memcpy(out + done, buffer + within, chunk);
        }
        done += chunk;
    }
    f->offset += done;
    return (i64)done;
}

i64 file_write(struct file_handle *f, const void *src, usize len) {
    if (!f || !f->node || !(f->node->flags & FS_USED)) return -K_EBADF;
    if (!len) return 0;
    struct vnode *node = f->node;
    if ((u64)f->offset + len > 0xffffffffUL) return -K_ENOSPC;
    u32 first = (u32)(f->offset / FS_BLOCK_BYTES);
    u32 last = (u32)((f->offset + len - 1) / FS_BLOCK_BYTES);
    u32 known = logical_blocks(node);
    if (first > known) return -K_EINVAL; /* 不支持空洞写 */
    /* 每个被触及的块都要先落到新块上，空间不足时在改动数据之前就失败。 */
    u32 needed = last + 1 - first;
    if (needed > fs_free) return -K_ENOSPC;
    struct vnode next = *node;
    u32 replaced[FS_RETIRED_MAX];
    u32 replaced_count = 0;
    const u8 *in = src;
    usize done = 0;
    while (done < len) {
        u32 logical = (u32)((f->offset + done) / FS_BLOCK_BYTES);
        usize within = (f->offset + done) % FS_BLOCK_BYTES;
        usize chunk = FS_BLOCK_BYTES - within;
        if (chunk > len - done) chunk = len - done;
        const u8 *source = in + done;
        if (logical < known) {
            /* 改写已有块：整块覆盖直接写，否则先把旧内容整块复制到新块再打补丁。 */
            u32 previous = map_block(&next, logical);
            bool whole = within == 0 && chunk == FS_BLOCK_BYTES;
            if (!whole) {
                const u8 *old = cache_fetch(previous);
                if (!old) break;
                memcpy(page_io, old, FS_BLOCK_BYTES);
            }
            i64 block = alloc_block(0);
            if (block < 0) break;
            u8 *buffer = cache_take((u32)block); /* 新块先整块清零 */
            if (!whole) memcpy(buffer, page_io, FS_BLOCK_BYTES);
            memcpy(buffer + within, source, chunk);
            if (cache_flush((u32)block) || replace_block(&next, logical, (u32)block)) {
                free_block((u32)block);
                break;
            }
            if (replaced_count < FS_RETIRED_MAX) replaced[replaced_count++] = previous;
        } else {
            i64 block = append_block(&next, logical);
            if (block < 0) break;
            /* 新块由 block_write_chunk 整块清零后再写，未覆盖的尾部保持全零。 */
            if (block_write_chunk((u32)block, within, source, chunk, true)) {
                revert_append(&next, (u32)block);
                break;
            }
        }
        done += chunk;
    }
    if (!done) return -K_ENOSPC;
    if ((u64)f->offset + done > next.size) next.size = (u32)(f->offset + done);
    int published = publish_ex(node, &next, replaced, replaced_count, false);
    if (published) return published; /* 元数据没落盘就不能向调用者报告写入成功 */
    f->offset += done;
    return (i64)done;
}

int vfs_list(void) {
    if (vfs_init()) return -K_EINVAL;
    for (u32 i = 0; i < fs_inodes; ++i)
        if (nodes[i].flags & FS_USED) printk("/%s\n", nodes[i].name);
    return 0;
}

int vfs_open(const char *path, struct vnode **result) { return open_node(path, result, true); }
int vfs_lookup(const char *path, struct vnode **result) { return open_node(path, result, false); }

/* 整文件重写：新内容全部落到新块，发布后抹掉旧 Bank 并回收旧块。 */
static int store_file(struct vnode *node, const u8 *data, usize size) {
    struct vnode next = *node;
    u32 old[FS_RETIRED_MAX];
    u32 old_count = 0;
    bool force = logical_blocks(node) > FS_RETIRED_MAX;
    if (!force)
        for (u32 i = 0; i < node->extents; ++i)
            for (u32 n = 0; n < node->ext[i].count; ++n)
                old[old_count++] = node->ext[i].start + n;
    next.extents = 0;
    usize done = 0;
    while (done < size) {
        u32 logical = (u32)(done / FS_BLOCK_BYTES);
        usize within = done % FS_BLOCK_BYTES;
        usize chunk = FS_BLOCK_BYTES - within;
        if (chunk > size - done) chunk = size - done;
        i64 fresh = append_block(&next, logical);
        if (fresh < 0) return -K_ENOSPC;
        /* 新块整块清零后只写有效区间，尾部不会残留任何旧数据。 */
        if (block_write_chunk((u32)fresh, within, data + done, chunk, true)) {
            revert_append(&next, (u32)fresh);
            return -K_EINVAL;
        }
        done += chunk;
    }
    next.size = (u32)size;
    return publish_ex(node, &next, old, old_count, force);
}

/* 恢复点沿用原布局，放在换页区之前的保留扇区，与文件数据区完全分离。 */
#define POINT_BASE 96UL
#define POINT_MAGIC 0x4553545250433031UL
_Static_assert(POINT_BASE + 6 <= 128, "恢复点不得侵入换页区");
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
    if (node->size > sizeof(((struct point *)0)->data)) return -K_ENOSPC;
    struct point p;
    memset(&p, 0, sizeof(p));
    rc = read_point(&p, NULL, NULL);
    if (rc && rc != -K_ENOENT) return rc;
    u64 generation = p.header.generation + 1;
    if (!generation) return -K_EINVAL;
    p.header = (struct point_header){.magic = POINT_MAGIC, .generation = generation,
                                     .size = node->size};
    memcpy(p.header.path, path, strlen(path) + 1);
    struct file_handle file = {.node = node, .offset = 0};
    if (file_read(&file, p.data, node->size) != (i64)node->size) return -K_EINVAL;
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
    } else {
        rc = vfs_lookup(path, &node);
        if (rc) return rc;
    }
    rc = vfs_open(path, &node);
    if (rc) return rc;
    return store_file(node, p.data, p.header.size);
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
    u8 content[sizeof(after.data)];
    struct file_handle file = {.node = live, .offset = 0};
    if (file_read(&file, content, after.header.size) != (i64)after.header.size) return -K_EINVAL;
    bool changed = false;
    for (usize i = 0; i < live->size; ++i) {
        if (before.data[i] == after.data[i] || content[i] == before.data[i]) continue;
        if (content[i] != after.data[i]) return -K_EAGAIN;
        content[i] = before.data[i];
        changed = true;
    }
    return changed ? store_file(live, content, live->size) : 0;
}
