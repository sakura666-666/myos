#include <console/printk.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>

/* 16 个根目录槽位，每槽 16 个 4 KiB 块（最大 64 KiB）。
 * 数据区放在 swap 之后：元数据 0..31，swap 128..1151，数据 1152..3199。 */
#define FS_SLOTS 16
#define FS_BLOCK_SIZE 4096UL
#define FS_BLOCK_SECTORS 8
#define FS_BLOCKS 16
#define FS_MAX_SIZE (FS_BLOCK_SIZE * FS_BLOCKS)
#define FS_DATA_BASE 1152UL
#define FS_SLOT_SECTORS (FS_BLOCK_SECTORS * FS_BLOCKS)
#define FS_MAGIC 0x4541535446533032UL
#define FS_CACHE_LINES 4

struct vnode {
    u64 generation;
    usize size;
    u32 base;
    u16 slot;
    u16 type; /* 1 = file, 0 = empty/deleted */
    char path[32];
};
static struct vnode nodes[FS_SLOTS];

/* 文件系统侧计数：挂载、开文件、读写次数、落盘扇区与缓存命中。 */
struct fs_counters { u64 mounts, opens, reads, writes, sectors, hits, misses; };
static struct fs_counters fs_counts;

struct record {
    u64 magic, generation, size;
    u32 base, type;
    char path[32];
    u8 padding[512 - 64];
};
_Static_assert(sizeof(struct record) == 512, "disk record");

static bool mounted;
static struct cache_line { u64 sector; bool valid; u8 data[FS_BLOCK_SIZE]; } cache[FS_CACHE_LINES];
static unsigned cache_hand;

static void cache_invalidate(u64 base) {
    for (unsigned i = 0; i < FS_CACHE_LINES; ++i)
        if (cache[i].valid && cache[i].sector >= base &&
            cache[i].sector < base + FS_SLOT_SECTORS)
            cache[i].valid = false;
}

/* 4 KiB 块缓存：4 行，轮转替换。写路径是 write-through，缓存和磁盘保持一致。 */
static u8 *cache_get(u64 sector) {
    for (unsigned i = 0; i < FS_CACHE_LINES; ++i)
        if (cache[i].valid && cache[i].sector == sector) {
            ++fs_counts.hits;
            return cache[i].data;
        }
    ++fs_counts.misses;
    struct cache_line *line = &cache[cache_hand++ % FS_CACHE_LINES];
    if (data_read_many(sector, line->data, FS_BLOCK_SECTORS)) {
        line->valid = false;
        return NULL;
    }
    line->sector = sector;
    line->valid = true;
    fs_counts.sectors += FS_BLOCK_SECTORS;
    return line->data;
}

void fs_stats_print(void) {
    printk("[fs] mounts=%lu opens=%lu reads=%lu writes=%lu sectors=%lu hits=%lu misses=%lu\n",
           fs_counts.mounts, fs_counts.opens, fs_counts.reads,
           fs_counts.writes, fs_counts.sectors, fs_counts.hits, fs_counts.misses);
}

/* 元数据双 bank：generation 奇偶决定写哪一扇区，旧 bank 保持可回退。 */
static int persist(struct vnode *v) {
    u64 gen = v->generation + 1;
    struct record r = {
        .magic = FS_MAGIC, .generation = gen, .size = v->size,
        .base = v->base, .type = v->type,
    };
    memcpy(r.path, v->path, sizeof(r.path));
    if (block_write(2 * v->slot + (gen & 1), &r)) return -K_EINVAL;
    ++fs_counts.sectors;
    v->generation = gen;
    return 0;
}

int vfs_init(void) {
    if (mounted) return 0;
    memset(nodes, 0, sizeof(nodes));
    for (unsigned slot = 0; slot < FS_SLOTS; ++slot) {
        for (unsigned bank = 0; bank < 2; ++bank) {
            struct record r;
            if (data_read(2 * slot + bank, &r)) return -K_EINVAL;
            ++fs_counts.sectors;
            if (r.magic != FS_MAGIC) continue;
            if (r.generation <= nodes[slot].generation) continue;
            if (r.type > 1) continue;
            if (r.type == 1) {
                if (r.size > FS_MAX_SIZE ||
                    r.base != FS_DATA_BASE + slot * FS_SLOT_SECTORS ||
                    r.path[0] != '/' || r.path[31]) continue;
            }
            struct vnode *n = &nodes[slot];
            n->slot = (u16)slot;
            n->base = FS_DATA_BASE + slot * FS_SLOT_SECTORS;
            n->type = (u16)r.type;
            n->size = r.type ? r.size : 0;
            n->generation = r.generation;
            memcpy(n->path, r.path, sizeof(n->path));
            if (r.type == 0) n->path[0] = 0;
        }
    }
    mounted = true;
    ++fs_counts.mounts;
    return 0;
}

static struct vnode *find_node(const char *path) {
    for (unsigned i = 0; i < FS_SLOTS; ++i)
        if (nodes[i].type && !strcmp(nodes[i].path, path)) return &nodes[i];
    return NULL;
}

static int open_node(const char *path, struct vnode **result, bool create) {
    if (vfs_init()) return -K_EINVAL;
    ++fs_counts.opens;
    if (!result) return -K_EINVAL;
    *result = NULL;
    if (!path || path[0] != '/' || !path[1]) return -K_EINVAL;
    usize len = strlen(path);
    if (len >= sizeof(nodes[0].path)) return -K_EINVAL;
    for (usize i = 1; i < len; ++i)
        if (path[i] == '/') return -K_EINVAL;
    struct vnode *node = find_node(path);
    if (node) {
        *result = node;
        return 0;
    }
    if (!create) return -K_ENOENT;
    for (unsigned i = 0; i < FS_SLOTS; ++i) {
        if (nodes[i].type) continue;
        u64 generation = nodes[i].generation;
        node = &nodes[i];
        memset(node, 0, sizeof(*node));
        node->slot = (u16)i;
        node->base = FS_DATA_BASE + i * FS_SLOT_SECTORS;
        node->type = 1;
        node->generation = generation;
        memcpy(node->path, path, len + 1);
        cache_invalidate(node->base);
        if (persist(node)) {
            memset(node, 0, sizeof(*node));
            return -K_EINVAL;
        }
        *result = node;
        return 0;
    }
    return -K_ENOSPC;
}

int vfs_unlink(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    struct vnode *node = find_node(path ? path : "");
    if (!node) return -K_ENOENT;
    cache_invalidate(node->base);
    node->type = 0;
    node->size = 0;
    node->path[0] = 0;
    return persist(node) ? -K_EINVAL : 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node || !f->node->type) return -K_EBADF;
    ++fs_counts.reads;
    if (f->offset >= f->node->size) return 0;
    usize n = len;
    if (n > f->node->size - f->offset) n = f->node->size - f->offset;
    u8 *out = dst;
    usize done = 0;
    while (done < n) {
        u64 block = (f->offset + done) / FS_BLOCK_SIZE;
        usize within = (f->offset + done) % FS_BLOCK_SIZE;
        usize chunk = FS_BLOCK_SIZE - within;
        if (chunk > n - done) chunk = n - done;
        u8 *data = cache_get(f->node->base + block * FS_BLOCK_SECTORS);
        if (!data) return done ? (i64)done : -K_EINVAL;
        memcpy(out + done, data + within, chunk);
        done += chunk;
    }
    f->offset += done;
    return (i64)done;
}

i64 file_write(struct file_handle *f, const void *src, usize len) {    if (!f || !f->node || !f->node->type) return -K_EBADF;
    ++fs_counts.writes;
    if (len > FS_MAX_SIZE - f->offset) return -K_ENOSPC;
    const u8 *in = src;
    usize done = 0;
    while (done < len) {
        u64 block = (f->offset + done) / FS_BLOCK_SIZE;
        usize within = (f->offset + done) % FS_BLOCK_SIZE;
        usize chunk = FS_BLOCK_SIZE - within;
        if (chunk > len - done) chunk = len - done;
        u64 sector = f->node->base + block * FS_BLOCK_SECTORS;
        u8 *data = cache_get(sector);
        if (!data) return done ? (i64)done : -K_EINVAL;
        memcpy(data + within, in + done, chunk);
        if (data_write_many(sector, data, FS_BLOCK_SECTORS))
            return done ? (i64)done : -K_EINVAL;
        fs_counts.sectors += FS_BLOCK_SECTORS;
        done += chunk;
    }
    if (f->offset + done > f->node->size) f->node->size = f->offset + done;
    if (persist(f->node)) return done ? (i64)done : -K_EINVAL;
    f->offset += done;
    return (i64)done;
}

i64 file_seek(struct file_handle *f, usize offset) {
    if (!f || !f->node || !f->node->type) return -K_EBADF;
    if (offset > f->node->size) return -K_EINVAL;
    f->offset = offset;
    return (i64)offset;
}

int vfs_list(void) {
    if (vfs_init()) return -K_EINVAL;
    for (unsigned i = 0; i < FS_SLOTS; ++i)
        if (nodes[i].type) printk("%s %lu\n", nodes[i].path, nodes[i].size);
    return 0;
}

int vfs_open(const char *path, struct vnode **result) { return open_node(path, result, true); }
int vfs_lookup(const char *path, struct vnode **result) { return open_node(path, result, false); }
