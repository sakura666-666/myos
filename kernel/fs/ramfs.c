/* 数据盘文件系统：按需分配块，容量跟随设备可用空间，支持多级目录与完整文件操作。
 *
 * 空间布局（扇区 512 B，数据块 4 KiB = 8 扇区，与换页共用一个整页传输路径）：
 *   [96, 102)         恢复点（2 个 Bank × 3 扇区，每份 ≤ 1 KiB，沿用原布局）
 *   [128, 16512)      换页区（见 SWAP_SECTOR，由进程/换页子系统决定）
 *   [16512, 设备容量) 本文件系统：超级块 2 扇区 + inode 表 + 数据块
 *   唯一例外是扇区 65535 带 `EASTOS-DISKBENCH-SCRATCH-V1` 签名的 64 MiB 裸盘基准镜像：
 *   [65535, 131072) 保留给带签名的裸盘压测，文件区上界退到 65536。
 *
 * 结构不变量：
 *   1. inode 0 固定是根目录（parent = FS_ROOT_PARENT），其余 inode 用 parent 串成目录树；
 *      目录本身不占数据块，子项靠扫描 inode 的 parent 字段得到，因此改名/移动只改一个字段；
 *   2. 文件数据以 4 KiB 块按需分配，最多 56 段 extent；`extent.start == 0` 表示一段空洞，
 *      不占空间，读取时按全零返回（seek 越过文件尾再写就产生这种洞）；
 *   3. 空闲块位图不落盘，挂载时由 inode 的 extent 重建；
 *   4. 每个 inode 有奇偶两个 Bank（512 B，CRC32）：新块先写、元数据后发布，崩溃可回退；
 *   5. 块缓存按需分配，最多 256 行 × 4 KiB = 1 MiB，文件数据不经内核大数组常驻；
 *   6. 删除采用"先标记后回收"：还有打开句柄时只置 DELETED，最后一个句柄关闭（或进程退出
 *      自动关闭）时才释放数据块并清空两个 Bank，避免把正在被读的数据抽走。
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
#define FS_CACHE_LINES     256                             /* 块缓存上限 1 MiB */
#define FS_RETIRED_MAX     16
#define FS_VERSION         3U
#define FS_SB_MAGIC        0x4541535446533032UL /* "EASTFS02" */
#define FS_NODE_MAGIC      0x45415354494e3033UL /* "EASTIN03" */
#define FS_NAME_MAX        32
#define FS_PATH_MAX        128
#define FS_ROOT_PARENT     0xffffU

enum { FS_FLAG_USED = 1U, FS_FLAG_DIR = 2U, FS_FLAG_DELETED = 4U };

_Static_assert(FS_BASE == 16512, "文件区必须紧接换页区");
_Static_assert(FS_BLOCK_BYTES == FS_BLOCK_SECTORS * 512, "块大小必须与扇区数一致");
_Static_assert(FS_BLOCK_BYTES == 4096, "块缓存与换页共用 4 KiB 整页传输");
_Static_assert(FS_CACHE_LINES * FS_BLOCK_BYTES <= 2UL * 1024 * 1024, "块缓存必须有固定上限");
_Static_assert(FS_BLOCK_MAX <= 0xffffffffUL / FS_BLOCK_SECTORS, "块号不得溢出 u32 扇区号");

/* 一段逻辑连续的数据块；start == 0 表示空洞。 */
struct extent {
    u32 start, count;
};

/* inode 的落盘格式，两个 Bank 各 512 B，内容布局完全一致。 */
struct vnode {
    u64 magic;
    u64 generation;
    u32 size;
    u32 flags;
    char name[FS_NAME_MAX];
    u16 extents;
    u16 parent;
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
static u16 open_count[FS_INODE_MAX];
static u8 block_map[FS_BLOCK_MAX / 8];
static u32 fs_blocks, fs_inodes, fs_inode_start, fs_data_start;
static u32 fs_free, alloc_hint;
static bool mounted, unreadable;

/* 两代之前被替换掉的块：等下一个 generation 落盘后再真正释放。 */
static u32 retired[FS_INODE_MAX][FS_RETIRED_MAX];
static u8 retired_count[FS_INODE_MAX];

/* 写穿式直映块缓存：文件读写不必每次重新发起设备事务。 */
/* Hart 0 owns the cache. A borrowed pointer lasts until the next lookup.
 * All modifications are write-through. A failed write discards its copy. */
#define WAYS 4
struct line { u8 *data; u32 tag; bool valid, hot; };
static struct line cache[FS_CACHE_LINES / WAYS][WAYS];
static unsigned hand[FS_CACHE_LINES / WAYS];
static u64 hits, misses, evictions, returned;
void cache_stats(u64 *h,u64 *m,u64 *e,u64 *r) {
    *h=hits; *m=misses; *e=evictions; *r=returned;
}
void cache_trim(void) {
    for (unsigned set=0; set<FS_CACHE_LINES/WAYS; ++set)
        for (unsigned i=0; i<WAYS; ++i) {
            struct line *l=&cache[set][i];
            if (l->data) { page_free(l->data); ++returned; }
            *l=(struct line){0};
        }
}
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
static struct line *find_line(u32 block) {
    struct line *set = cache[block % (FS_CACHE_LINES / WAYS)];
    for (unsigned i=0;i<WAYS;++i)
        if (set[i].valid && set[i].tag==block) return &set[i];
    return NULL;
}

static u8 *get_block(u32 block, bool fresh) {
    struct line *l=find_line(block);
    if (l) {
        ++hits;
        l->hot=true;
        if (fresh) memset(l->data,0,FS_BLOCK_BYTES);
        return l->data;
    }
    ++misses;
    unsigned key=block % (FS_CACHE_LINES / WAYS);
    struct line *set=cache[key];
    for (unsigned i=0;i<WAYS;++i) {
        if (set[i].valid) continue;
        l=&set[i];
        if (!l->data && page_free_count()>64) l->data=page_alloc();
        if (l->data) break;
        l=NULL;
    }
    if (!l) {
        for (unsigned i=0;i<2*WAYS;++i) {
            struct line *q=&set[hand[key]++ % WAYS];
            if (!q->data) continue;
            if (q->hot) { q->hot=false; continue; }
            l=q; ++evictions; break;
        }
    }
    if (!l) {
        /* No page in this set under pressure: return clean pages first. */
        cache_trim();
        l=set;
        if (!(l->data=page_alloc())) return NULL;
    }
    l->valid=false;
    if (fresh) memset(l->data,0,FS_BLOCK_BYTES);
    else if (data_transfer_page(block_sector(block),l->data,false)) return NULL;
    l->tag=block;
    l->valid=true;
    return l->data;
}
static u8 *cache_fetch(u32 block) { return get_block(block,false); }
static u8 *cache_take(u32 block) { return get_block(block,true); }
static int cache_flush(u32 block) {
    struct line *l=find_line(block);
    if (!l) return -K_EINVAL;
    if (!data_transfer_page(block_sector(block),l->data,true)) return 0;
    l->valid=false;
    return -K_EINVAL;
}

static int block_write_chunk(u32 block, usize within, const void *src, usize len, bool fresh) {
    if (within > FS_BLOCK_BYTES || len > FS_BLOCK_BYTES - within) return -K_EINVAL;
    u8 *buffer = fresh ? cache_take(block) : cache_fetch(block);
    if (!buffer) return -K_EINVAL;
    memcpy(buffer + within, src, len);
    return cache_flush(block);
}

/* 逻辑块总数（含空洞，因此等于文件可寻址的块数）。 */
static u32 logical_blocks(const struct vnode *node) {
    u32 total = 0;
    for (u32 i = 0; i < node->extents; ++i) total += node->ext[i].count;
    return total;
}

/* 逻辑块 -> 物理块；0 表示空洞或超出文件尾。 */
static u32 map_block(const struct vnode *node, u32 logical) {
    u32 base = 0;
    for (u32 i = 0; i < node->extents; ++i) {
        if (logical < base + node->ext[i].count) {
            if (!node->ext[i].start) return 0; /* 洞 */
            return node->ext[i].start + (logical - base);
        }
        base += node->ext[i].count;
    }
    return 0;
}

static u32 real_blocks(const struct vnode *node) {
    u32 total = 0;
    for (u32 i = 0; i < node->extents; ++i)
        if (node->ext[i].start) total += node->ext[i].count;
    return total;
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
    /* 0 号块保留为"无块"哨兵，洞也不会引用它。 */
    if (!block || block >= fs_blocks || !bit_test(block_map, block)) return;
    bit_clear(block_map, block);
    ++fs_free;
    if (block < alloc_hint) alloc_hint = block;
}

static void free_extents(struct vnode *node) {
    for (u32 i = 0; i < node->extents; ++i) {
        if (!node->ext[i].start) continue; /* 洞没有占用块 */
        for (u32 n = 0; n < node->ext[i].count; ++n) free_block(node->ext[i].start + n);
    }
    node->extents = 0;
    node->size = 0;
}

/* 在末尾追加一段（真实块或洞）；能合并就合并。 */
static bool append_extent(struct vnode *node, u32 start, u32 count) {
    u32 index = node->extents;
    if (index && !start && !node->ext[index - 1].start) {
        node->ext[index - 1].count += count;
        return true;
    }
    if (index && start && node->ext[index - 1].start &&
        node->ext[index - 1].start + node->ext[index - 1].count == start) {
        node->ext[index - 1].count += count;
        return true;
    }
    if (index >= FS_EXTENTS) return false;
    node->ext[node->extents++] = (struct extent){start, count};
    return true;
}

/* 在文件末尾顺序追加一个真实块（store_file 专用，不产生洞）。 */
static i64 append_block(struct vnode *node, u32 logical) {
    if (logical != logical_blocks(node)) return -K_EINVAL;
    u32 total = logical_blocks(node);
    u32 prefer = 0;
    if (total && map_block(node, total - 1) + 1 < fs_blocks) prefer = map_block(node, total - 1) + 1;
    i64 block = alloc_block(prefer);
    if (block < 0) return block;
    if (!append_extent(node, (u32)block, 1)) {
        free_block((u32)block);
        return -K_ENOSPC;
    }
    return block;
}

/* 把某个逻辑块改指向新块；必要时把原 extent 一分为三（洞同样适用）。 */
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

/* 把一个新块放到逻辑位置：覆盖已有块、补空洞或顺序追加。 */
static int place_block(struct vnode *node, u32 logical, u32 block) {
    u32 total = logical_blocks(node);
    if (logical < total) return replace_block(node, logical, block);
    if (logical > total) {
        /* 用一段洞填平 [total, logical)，洞不占磁盘空间。 */
        if (!append_extent(node, 0, logical - total)) return -K_ENOSPC;
    }
    if (!append_extent(node, block, 1)) return -K_ENOSPC;
    return 0;
}

/* 撤销刚追加的块：写失败时必须把 extent 与位图一起回滚。 */
static void revert_append(struct vnode *node, u32 block) {
    u32 index = node->extents;
    if (index && node->ext[index - 1].start == block && node->ext[index - 1].count == 1) --node->extents;
    else if (index && node->ext[index - 1].start == block) --node->ext[index - 1].count;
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
    for (u32 i = 0; i < retired_count[index]; ++i) free_block(retired[index][i]);
    retired_count[index] = 0;
    if (force) {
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

/* 回收一个 inode：释放数据块、清空两个 Bank，重启后不会再读到它。 */
static void erase_node(u32 index) {
    if (index >= fs_inodes) return;
    free_extents(&nodes[index]);
    for (u32 i = 0; i < retired_count[index]; ++i) free_block(retired[index][i]);
    retired_count[index] = 0;
    open_count[index] = 0;
    static const u8 empty[512];
    u64 base = (u64)fs_inode_start + (u64)index * 2;
    block_write(base, empty);
    block_write(base + 1, empty);
    memset(&nodes[index], 0, sizeof(nodes[index]));
}

static bool node_valid(const struct vnode *node, unsigned bank) {
    if (node->magic != FS_NODE_MAGIC || !node->generation ||
        (node->generation & 1U) != bank) return false;
    if (node->extents > FS_EXTENTS) return false;
    u32 total = 0;
    for (u32 i = 0; i < node->extents; ++i) {
        if (!node->ext[i].count) return false;
        if (node->ext[i].start) {
            if (node->ext[i].start >= fs_blocks ||
                node->ext[i].count > fs_blocks - node->ext[i].start) return false;
        }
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

/* 判定一个超级块副本是否可用于挂载：魔数/版本/CRC/几何都要对上。 */
static int super_check(const struct superblock *super) {
    if (super->magic != FS_SB_MAGIC || super->version != FS_VERSION) return -K_ENOENT;
    if (super->crc != super_crc(super)) return -K_EINVAL;
    if (super->block_count != fs_blocks || super->inode_count != fs_inodes ||
        super->inode_start != fs_inode_start || super->data_start != fs_data_start ||
        super->block_sectors != FS_BLOCK_SECTORS) return -K_EINVAL;
    return 0;
}

/* 只有整个扇区全零才算"全新空盘"；非零但没有可用超级块属于损坏或旧格式。 */
static bool sector_is_zero(const u8 *sector) {
    for (unsigned i = 0; i < 512; ++i)
        if (sector[i]) return false;
    return true;
}

/* 空盘：写两份超级块并把 inode 区清零，避免残留被误读。只在确认全零后调用。 */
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
    /* inode 区（含两个 Bank）整段清零，最多 4 MiB，按 64 KiB 批量写。 */
    u64 first = fs_inode_start, last = (u64)fs_inode_start + (u64)fs_inodes * 2;
    while (first < last) {
        u32 chunk = (u32)(last - first);
        if (chunk > PAGE_BLOCK_SIZE / 512) chunk = PAGE_BLOCK_SIZE / 512;
        if (swap_zero_range(first, chunk * 512)) return -K_EINVAL;
        first += chunk;
    }
    if (block_write(FS_BASE, &older) || block_write(FS_BASE + 1, &current)) return -K_EINVAL;
    printk("[fs] formatted: device=%lu MiB, data=%lu blocks x %lu B = %lu MiB, inodes=%lu\n",
           (u64)data_capacity() * 512 / (1024 * 1024), (u64)fs_blocks, (u64)FS_BLOCK_BYTES,
           (u64)fs_blocks * FS_BLOCK_BYTES / (1024 * 1024), (u64)fs_inodes);
    return 0;
}

/* 挂载：读 inode 表，按 extent 重建空闲块位图。 */
/* 挂载时重建两代的块所有权。相同逻辑位置的共享块只计一次；
 * 仅旧代持有的块在覆盖旧 Bank 后才可复用。 */
static int reserve_blocks(u32 index, const struct vnode *node, bool fallback) {
    u32 logical = 0;
    for (u32 e = 0; e < node->extents; ++e) {
        struct extent ext = node->ext[e];
        if (ext.start) {
            for (u32 n = 0; n < ext.count; ++n) {
                u32 block = ext.start + n;
                if (fallback && map_block(&nodes[index], logical + n) == block) continue;
                /* 旧盘若已有跨文件重叠，无法推断原内容，拒绝挂载。 */
                if (bit_test(block_map, block)) return -K_EINVAL;
                bit_set(block_map, block);
                --fs_free;
                /* 大文件强制截断若中断在清除旧 Bank 前，超额块保留到下次挂载。 */
                if (fallback && retired_count[index] < FS_RETIRED_MAX)
                    retired[index][retired_count[index]++] = block;
            }
        }
        logical += ext.count;
    }
    return 0;
}

static int load_inodes(void) {
    static const struct vnode empty;
    memset(nodes, 0, sizeof(nodes));
    memset(open_count, 0, sizeof(open_count));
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
            struct vnode candidate, best, older = empty;
            bool occupied = false;
            best = empty;
            for (unsigned bank = 0; bank < 2; ++bank) {
                memcpy(&candidate, mount_io + (usize)i * 1024 + bank * 512, sizeof(candidate));
                if (memcmp(&candidate, &empty, sizeof(candidate))) occupied = true;
                if (!node_valid(&candidate, bank)) continue;
                if (candidate.generation > best.generation) {
                    older = best;
                    best = candidate;
                } else {
                    older = candidate;
                }
            }
            if (!(best.flags & FS_FLAG_USED)) {
                /* 有内容却没有任何有效 Bank：保守地认为这个槽可能藏着文件。 */
                if (occupied) unreadable = true;
                continue;
            }
            if (base + i == 0) {
                if (!(best.flags & FS_FLAG_DIR) || best.parent != FS_ROOT_PARENT)
                    best.flags |= FS_FLAG_DELETED;
            } else if (best.parent >= fs_inodes) {
                best.flags |= FS_FLAG_DELETED; /* 父目录不存在：隐藏，避免挂到错的树上 */
            }
            u32 index = base + i;
            nodes[index] = best;
            if (reserve_blocks(index, &best, false) ||
                reserve_blocks(index, &older, true)) {
                printk("[fs] mount refused: conflicting block ownership at inode %u\n", index);
                return -K_EINVAL;
            }
        }
    }
    /* 上次崩溃在"标记删除"和"回收"之间：这里补完回收。 */
    for (u32 i = 0; i < fs_inodes; ++i)
        if (nodes[i].flags & FS_FLAG_DELETED) erase_node(i);
    return 0;
}

/* 挂载状态：0 未尝试、1 已挂载、2 已拒绝。拒绝后所有文件系统调用直接失败，
 * 不再重试、更不会写盘——"挂载失败"绝不等于"可以格式化"。 */
enum { FS_MOUNT_ATTEMPT = 0, FS_MOUNT_DONE = 1, FS_MOUNT_REFUSED = 2 };
static u8 mount_state;

/* 拒绝挂载时给出可区分的原因：设备读错 / 旧格式版本 / 元数据损坏。 */
static void report_refusal(const struct superblock *a, const struct superblock *b) {
    unsigned version = 0;
    if (a->magic == FS_SB_MAGIC) version = a->version;
    else if (b->magic == FS_SB_MAGIC) version = b->version;
    if (version && version != FS_VERSION)
        printk("[fs] mount refused: unsupported on-disk version %u (expected %u), no migration\n",
               version, FS_VERSION);
    else
        printk("[fs] mount refused: superblock damaged or geometry mismatch, disk untouched\n");
}

int vfs_init(void) {
    if (mounted) return 0;
    if (mount_state == FS_MOUNT_REFUSED) return -K_EINVAL;
    u64 capacity = data_capacity();
    if (!capacity) {
        mount_state = FS_MOUNT_REFUSED;
        return -K_EINVAL;
    }
    geometry(capacity);
    if (fs_blocks < 32 || fs_inodes < 64) {
        mount_state = FS_MOUNT_REFUSED;
        return -K_EINVAL;
    }
    u8 raw_a[512], raw_b[512];
    if (data_read(FS_BASE, raw_a) || data_read(FS_BASE + 1, raw_b)) {
        printk("[fs] mount refused: device read error, disk untouched\n");
        mount_state = FS_MOUNT_REFUSED;
        return -K_EINVAL;
    }
    struct superblock a, b;
    memcpy(&a, raw_a, sizeof(a));
    memcpy(&b, raw_b, sizeof(b));
    if (sector_is_zero(raw_a) && sector_is_zero(raw_b)) {
        /* 全新空盘：唯一允许自动格式化的情形。 */
        if (format()) {
            mount_state = FS_MOUNT_REFUSED;
            return -K_EINVAL;
        }
    } else if (super_check(&a) && super_check(&b)) {
        report_refusal(&a, &b);
        mount_state = FS_MOUNT_REFUSED;
        return -K_EINVAL;
    }
    if (load_inodes()) {
        mount_state = FS_MOUNT_REFUSED;
        return -K_EINVAL;
    }
    if (!(nodes[0].flags & FS_FLAG_USED) || !(nodes[0].flags & FS_FLAG_DIR)) {
        struct vnode root;
        memset(&root, 0, sizeof(root));
        root.flags = FS_FLAG_USED | FS_FLAG_DIR;
        root.parent = FS_ROOT_PARENT;
        if (publish(&nodes[0], &root)) {
            mount_state = FS_MOUNT_REFUSED;
            return -K_EINVAL;
        }
    }
    mount_state = FS_MOUNT_DONE;
    mounted = true;
    return 0;
}

/* ---- 目录树 ---------------------------------------------------------- */

/* 在父目录下按名字找子项；DELETED 的项对查找不可见。 */
static int child_lookup(u16 parent, const char *name, u16 *out) {
    for (u32 i = 1; i < fs_inodes; ++i) {
        if (!(nodes[i].flags & FS_FLAG_USED) || (nodes[i].flags & FS_FLAG_DELETED)) continue;
        if (nodes[i].parent != parent) continue;
        if (!strcmp(nodes[i].name, name)) {
            *out = (u16)i;
            return 0;
        }
    }
    /* 有坏 inode 时不敢断定名字不存在，避免新文件静默覆写待排查的槽。 */
    return unreadable ? -K_EINVAL : -K_ENOENT;
}

static bool dir_has_children(u16 index) {
    for (u32 i = 1; i < fs_inodes; ++i)
        if ((nodes[i].flags & (FS_FLAG_USED | FS_FLAG_DELETED)) == FS_FLAG_USED &&
            nodes[i].parent == index) return true;
    return false;
}

static bool name_ok(const char *name) {
    usize length = strlen(name);
    if (!length || length >= FS_NAME_MAX) return false;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return false;
    return true;
}

/* 绝对路径 -> inode 下标；"/" 是根。不接受空段、".."、"~" 与尾部斜杠。 */
static int resolve(const char *path, u16 *out) {
    if (!path || path[0] != '/') return -K_EINVAL;
    usize length = strlen(path);
    if (!length || length >= FS_PATH_MAX) return -K_EINVAL;
    u16 current = 0;
    const char *p = path + 1;
    if (!*p) {
        *out = 0;
        return 0;
    }
    while (*p) {
        char name[FS_NAME_MAX];
        usize n = 0;
        while (*p && *p != '/') {
            if (n + 1 >= sizeof(name)) return -K_EINVAL;
            name[n++] = *p++;
        }
        name[n] = 0;
        if (!name_ok(name)) return -K_EINVAL;
        if (!(nodes[current].flags & FS_FLAG_DIR)) return -K_ENOTDIR;
        int rc = child_lookup(current, name, &current);
        if (rc) return rc;
        if (*p == '/') {
            ++p;
            if (!*p) return -K_EINVAL; /* 尾部斜杠 */
        }
    }
    *out = current;
    return 0;
}

/* 绝对路径 -> 父目录 + 最后一段名字；父目录必须存在且是目录。 */
static int resolve_parent(const char *path, u16 *parent, char *leaf) {
    if (!path || path[0] != '/') return -K_EINVAL;
    usize length = strlen(path);
    if (length < 2 || length >= FS_PATH_MAX) return -K_EINVAL;
    if (path[length - 1] == '/') return -K_EINVAL;
    usize last = 0;
    for (usize i = 0; i < length; ++i)
        if (path[i] == '/') last = i;
    usize name_length = length - last - 1;
    if (!name_length || name_length >= FS_NAME_MAX) return -K_EINVAL;
    memcpy(leaf, path + last + 1, name_length + 1);
    if (!name_ok(leaf)) return -K_EINVAL;
    if (!last) {
        *parent = 0;
    } else {
        char parent_path[FS_PATH_MAX];
        memcpy(parent_path, path, last);
        parent_path[last] = 0;
        int rc = resolve(parent_path, parent);
        if (rc) return rc;
    }
    if (!(nodes[*parent].flags & FS_FLAG_DIR)) return -K_ENOTDIR;
    return 0;
}

/* 在指定目录里创建一个空 inode（文件或目录）。 */
static int create_node(u16 parent, const char *name, u32 kind, u16 *out) {
    if (unreadable) return -K_EINVAL;
    for (u32 i = 1; i < fs_inodes; ++i) {
        if (nodes[i].flags) continue;
        struct vnode fresh;
        memset(&fresh, 0, sizeof(fresh));
        fresh.flags = FS_FLAG_USED | kind;
        fresh.parent = parent;
        memcpy(fresh.name, name, strlen(name) + 1);
        if (publish(&nodes[i], &fresh)) return -K_EINVAL;
        *out = (u16)i;
        return 0;
    }
    return -K_ENOSPC;
}

/* ---- 打开 / 关闭 / 读写 ---------------------------------------------- */

int vfs_open_mode(const char *path, u32 mode, struct file_handle *file) {
    if (vfs_init()) return -K_EINVAL;
    if (!file) return -K_EINVAL;
    u16 parent, index;
    char leaf[FS_NAME_MAX];
    int rc = resolve_parent(path, &parent, leaf);
    if (rc) return rc;
    rc = child_lookup(parent, leaf, &index);
    bool existed = rc == 0;
    if (rc && rc != -K_ENOENT) return rc;
    if (existed) {
        if (nodes[index].flags & FS_FLAG_DIR) return -K_EISDIR;
        if (mode == VFS_OPEN_EXCL) return -K_EEXIST;
        if (mode == VFS_OPEN_TRUNC) {
            struct vnode next = nodes[index];
            u32 old[FS_RETIRED_MAX];
            u32 old_count = 0;
            bool force = real_blocks(&nodes[index]) > FS_RETIRED_MAX;
            if (!force)
                for (u32 e = 0; e < nodes[index].extents; ++e) {
                    if (!nodes[index].ext[e].start) continue;
                    for (u32 n = 0; n < nodes[index].ext[e].count; ++n)
                        old[old_count++] = nodes[index].ext[e].start + n;
                }
            next.extents = 0;
            next.size = 0;
            if (publish_ex(&nodes[index], &next, old, old_count, force)) return -K_EINVAL;
        }
    } else {
        if (mode == VFS_OPEN_EXISTING) return -K_ENOENT;
        rc = create_node(parent, leaf, 0, &index);
        if (rc) return rc;
    }
    if (open_count[index] == 0xffff) return -K_ENOSPC;
    ++open_count[index];
    *file = (struct file_handle){
        .node = &nodes[index],
        .offset = mode == VFS_OPEN_APPEND ? nodes[index].size : 0,
        .flags = mode == VFS_OPEN_APPEND ? VFS_HANDLE_APPEND : 0,
        .index = index,
    };
    return 0;
}

int vfs_close(struct file_handle *file) {
    if (!file || !file->node) return -K_EBADF;
    u32 index = file->index;
    if (index < fs_inodes && open_count[index]) --open_count[index];
    if (index < fs_inodes && (nodes[index].flags & FS_FLAG_DELETED) && !open_count[index])
        erase_node(index);
    *file = (struct file_handle){0};
    return 0;
}

/* 进程退出时由内核调用：自动关闭所有句柄，顺带完成 unlink 的延迟回收。 */
void vfs_release_all(struct file_handle *files, unsigned count) {
    for (unsigned i = 0; i < count; ++i)
        if (files[i].node) vfs_close(&files[i]);
}

i64 vfs_seek(struct file_handle *file, i64 offset, u32 whence) {
    if (!file || !file->node) return -K_EBADF;
    if (!(file->node->flags & FS_FLAG_USED) || (file->node->flags & FS_FLAG_DIR)) return -K_EBADF;
    i64 base;
    if (whence == 0) base = 0;                                  /* SEEK_SET */
    else if (whence == 1) base = (i64)file->offset;             /* SEEK_CUR */
    else if (whence == 2) base = (i64)file->node->size;         /* SEEK_END */
    else return -K_EINVAL;
    if (offset < -base || offset > 0xffffffffLL - base) return -K_EINVAL;
    i64 next = base + offset;
    file->offset = (usize)next;
    return next;                                                /* 64 位，不做 int 截断 */
}

usize file_remaining(const struct file_handle *f) {
    if (!f || !f->node) return 0;
    return f->offset < f->node->size ? f->node->size - f->offset : 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node || !(f->node->flags & FS_FLAG_USED) ||
        (f->node->flags & FS_FLAG_DIR)) return -K_EBADF;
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
            memset(out + done, 0, chunk); /* 洞：不会读出任何旧块残留 */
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

/* 新块尽量紧跟在逻辑上前一块之后：顺序追加只产生一个 extent，不会因为
 * 写时复制的换块而把文件打散成 56 段上限。 */
static u32 prefer_contiguous(const struct vnode *node, u32 logical) {
    if (!logical) return 0;
    u32 previous = map_block(node, logical - 1);
    return previous && previous + 1 < fs_blocks ? previous + 1 : 0;
}

i64 file_write(struct file_handle *f, const void *src, usize len) {
    if (!f || !f->node || !(f->node->flags & FS_FLAG_USED) ||
        (f->node->flags & FS_FLAG_DIR)) return -K_EBADF;
    if (!len) return 0;
    struct vnode *node = f->node;
    if (f->flags & VFS_HANDLE_APPEND) f->offset = node->size;
    if ((u64)f->offset + len > 0xffffffffUL) return -K_ENOSPC;
    u32 first = (u32)(f->offset / FS_BLOCK_BYTES);
    u32 last = (u32)((f->offset + len - 1) / FS_BLOCK_BYTES);
    /* 整次写都在已发布尺寸之外时是追加：块里没有已发布的字节，可以就地写，
     * 顺序小块写因此不会每写几十字节就换一次物理块。 */
    bool appending = f->offset >= node->size;
    u32 needed = 0;
    if (appending) {
        for (u32 lb = first; lb <= last; ++lb)
            if (!map_block(node, lb)) ++needed;
    } else {
        needed = last + 1 - first; /* 覆盖：每个被触及的块都要复制到新块 */
    }
    if (needed > fs_free) return -K_ENOSPC;
    /* 回退或发布失败后，已分配尾块在 EOF 之外可能残留未提交的追加。
     * 即使新写入落在下一块，也必须先把即将暴露的间隙清零。 */
    usize tail = node->size % FS_BLOCK_BYTES;
    if (f->offset > node->size && tail) {
        u32 block = map_block(node, node->size / FS_BLOCK_BYTES);
        if (block) {
            u8 *buffer = cache_fetch(block);
            if (!buffer) return -K_EINVAL;
            usize gap = f->offset - node->size;
            if (gap > FS_BLOCK_BYTES - tail) gap = FS_BLOCK_BYTES - tail;
            memset(buffer + tail, 0, gap);
            if (cache_flush(block)) return -K_EINVAL;
        }
    }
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
        u32 existing = map_block(&next, logical);
        if (appending && existing) {
            /* 追加进已分配块：写入区间全部 ≥ 已发布 size，任何一代元数据都不引用这些字节。 */
            if (block_write_chunk(existing, within, source, chunk, false)) break;
            done += chunk;
            continue;
        }
        if (appending) {
            i64 block = alloc_block(prefer_contiguous(&next, logical));
            if (block < 0) break;
            if (block_write_chunk((u32)block, within, source, chunk, true) ||
                place_block(&next, logical, (u32)block)) {
                free_block((u32)block);
                break;
            }
            done += chunk;
            continue;
        }
        /* 覆盖已发布数据：写时复制到新块，旧块留给可回退的上一代。 */
        bool whole = within == 0 && chunk == FS_BLOCK_BYTES;
        if (existing && !whole) {
            const u8 *old = cache_fetch(existing);
            if (!old) break;
            memcpy(page_io, old, FS_BLOCK_BYTES);
        }
        i64 block = alloc_block(prefer_contiguous(&next, logical));
        if (block < 0) break;
        u8 *buffer = cache_take((u32)block); /* 新块先整块清零 */
        if (!buffer) { free_block((u32)block); break; }
        if (existing && !whole) memcpy(buffer, page_io, FS_BLOCK_BYTES);
        memcpy(buffer + within, source, chunk);
        if (cache_flush((u32)block) || place_block(&next, logical, (u32)block)) {
            free_block((u32)block);
            break;
        }
        if (existing && replaced_count < FS_RETIRED_MAX) replaced[replaced_count++] = existing;
        done += chunk;
    }
    if (!done) return -K_ENOSPC;
    if ((u64)f->offset + done > next.size) next.size = (u32)(f->offset + done);
    int published = publish_ex(node, &next, replaced, replaced_count, false);
    if (published) return published; /* 元数据没落盘就不能向调用者报告写入成功 */
    f->offset += done;
    return (i64)done;
}

/* ---- 目录与文件管理 -------------------------------------------------- */

int vfs_mkdir(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    u16 parent, existing, created;
    char leaf[FS_NAME_MAX];
    int rc = resolve_parent(path, &parent, leaf);
    if (rc) return rc;
    if (!child_lookup(parent, leaf, &existing)) return -K_EEXIST;
    rc = create_node(parent, leaf, FS_FLAG_DIR, &created);
    return rc;
}

int vfs_unlink(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    u16 index;
    int rc = resolve(path, &index);
    if (rc) return rc;
    if (!index) return -K_EINVAL; /* 根目录不允许删除 */
    if (nodes[index].flags & FS_FLAG_DIR) {
        if (dir_has_children(index)) return -K_ENOTEMPTY;
        erase_node(index); /* 目录不占数据块，也没有打开句柄 */
        return 0;
    }
    struct vnode next = nodes[index];
    next.flags |= FS_FLAG_DELETED;
    if (publish(&nodes[index], &next)) return -K_EINVAL; /* 先让删除持久化 */
    if (!open_count[index]) erase_node(index);           /* 没有句柄才真正回收 */
    return 0;
}

int vfs_rename(const char *old_path, const char *new_path) {
    if (vfs_init()) return -K_EINVAL;
    u16 index, parent, existing;
    char leaf[FS_NAME_MAX];
    int rc = resolve(old_path, &index);
    if (rc) return rc;
    if (!index) return -K_EINVAL;
    rc = resolve_parent(new_path, &parent, leaf);
    if (rc) return rc;
    if (!child_lookup(parent, leaf, &existing)) return -K_EEXIST;
    if (nodes[index].flags & FS_FLAG_DIR) {
        /* 目录不能移进自己或自己的子孙目录。 */
        u16 walk = parent;
        while (walk != FS_ROOT_PARENT && walk < fs_inodes) {
            if (walk == index) return -K_EINVAL;
            walk = nodes[walk].parent;
        }
    }
    struct vnode next = nodes[index];
    next.parent = parent;
    memset(next.name, 0, sizeof(next.name));
    memcpy(next.name, leaf, strlen(leaf) + 1);
    return publish(&nodes[index], &next);
}

int vfs_dirlist(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    u16 index;
    int rc = resolve(path, &index);
    if (rc) return rc;
    if (!(nodes[index].flags & FS_FLAG_DIR)) return -K_ENOTDIR;
    for (u32 i = 1; i < fs_inodes; ++i) {
        if ((nodes[i].flags & (FS_FLAG_USED | FS_FLAG_DELETED)) != FS_FLAG_USED) continue;
        if (nodes[i].parent != index) continue;
        if (!index) printk("/%s\n", nodes[i].name);
        else printk("%s/%s\n", path, nodes[i].name);
    }
    return 0;
}

/* SYS_LIST 仍列出根目录，保持旧 shell 的 ls 行为。 */
int vfs_list(void) { return vfs_dirlist("/"); }

int vfs_lookup(const char *path, struct vnode **result) {
    if (vfs_init()) return -K_EINVAL;
    if (!result) return -K_EINVAL;
    u16 index;
    int rc = resolve(path, &index);
    if (rc) return rc;
    if (nodes[index].flags & FS_FLAG_DIR) return -K_EISDIR;
    *result = &nodes[index];
    return 0;
}

int vfs_open(const char *path, struct vnode **result) {
    struct file_handle handle;
    int rc = vfs_open_mode(path, VFS_OPEN_CREATE, &handle);
    if (rc) return rc;
    *result = handle.node;
    vfs_close(&handle);
    return 0;
}

/* ---- 恢复点：沿用扇区 96..101 的 2 个 Bank ---------------------------- */

#define POINT_BASE 96UL
#define POINT_MAGIC 0x4553545250433031UL
_Static_assert(POINT_BASE + 6 <= 128, "恢复点不得侵入换页区");
struct point_header {
    u64 magic, generation;
    u32 size;
    char path[32]; /* 零填充，满 32 字节时无结尾 NUL，禁止按 C 字符串读取。 */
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
    char key[sizeof(best->header.path)] = {0};
    if (path) {
        usize length = strlen(path);
        if (length > sizeof(key)) return -K_EINVAL;
        memcpy(key, path, length);
    }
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
            h->size > sizeof(candidate.data) || h->path[0] != '/') continue;
        if (data_read(sector + 1, candidate.data) ||
            data_read(sector + 2, candidate.data + 512)) return -K_EINVAL;
        if (point_crc(&candidate) != h->crc) continue;
        valid = true;
        if (path && memcmp(key, h->path, sizeof(key))) continue;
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

/* 整文件重写：新内容全部落到新块，发布后抹掉旧 Bank 并回收旧块。 */
static int store_file(struct vnode *node, const u8 *data, usize size) {
    struct vnode next = *node;
    u32 old[FS_RETIRED_MAX];
    u32 old_count = 0;
    bool force = real_blocks(node) > FS_RETIRED_MAX;
    if (!force)
        for (u32 i = 0; i < node->extents; ++i) {
            if (!node->ext[i].start) continue;
            for (u32 n = 0; n < node->ext[i].count; ++n)
                old[old_count++] = node->ext[i].start + n;
        }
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

int vfs_checkpoint(const char *path) {
    struct vnode *node;
    int rc = vfs_lookup(path, &node);
    if (rc) return rc;
    usize length = strlen(path);
    if (length > sizeof(((struct point_header *)0)->path)) return -K_EINVAL;
    if (node->size > sizeof(((struct point *)0)->data)) return -K_ENOSPC;
    struct point p;
    memset(&p, 0, sizeof(p));
    rc = read_point(&p, NULL, NULL);
    if (rc && rc != -K_ENOENT) return rc;
    u64 generation = p.header.generation + 1;
    if (!generation) return -K_EINVAL;
    p.header = (struct point_header){.magic = POINT_MAGIC, .generation = generation,
                                     .size = node->size};
    memcpy(p.header.path, path, length);
    struct file_handle file = {.node = node, .offset = 0, .index = (u32)(node - nodes)};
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
    /* read_point 已对两份路径做定长精确匹配。 */
    if (!before.header.generation || before.header.generation + 1 != after.header.generation)
        return -K_ENOENT;
    struct vnode *live;
    rc = vfs_lookup(path, &live);
    if (rc) return rc;
    if (before.header.size != after.header.size || live->size != after.header.size)
        return -K_EINVAL;
    u8 content[sizeof(after.data)];
    struct file_handle file = {.node = live, .offset = 0, .index = (u32)(live - nodes)};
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
