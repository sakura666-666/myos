#include <console/printk.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>

/* 16 个槽位，槽 0 固定为根目录，其余给文件/子目录。
 * 每个槽 16 个 4 KiB 块；目录的数据块里存 32 字节定长表项。
 * 布局：元数据 0..31，swap 128..1151，数据 1152..3199。 */
#define FS_SLOTS 16
#define FS_BLOCK_SIZE 4096UL
#define FS_BLOCK_SECTORS 8
#define FS_BLOCKS 16
#define FS_MAX_SIZE (FS_BLOCK_SIZE * FS_BLOCKS)
#define FS_DATA_BASE 1152UL
#define FS_SLOT_SECTORS (FS_BLOCK_SECTORS * FS_BLOCKS)
#define FS_MAGIC 0x4541535446533033UL
#define FS_CACHE_LINES 4
#define FS_NAME_MAX 27
#define FS_DEPTH_MAX 4

struct vnode {
    u64 generation;
    usize size;
    u32 base;
    u16 slot;
    u16 type; /* 0 = empty, 1 = file, 2 = directory */
};
static struct vnode nodes[FS_SLOTS];

struct dirent {
    char name[28];
    u16 slot;
    u16 type;
};
_Static_assert(sizeof(struct dirent) == 32, "directory entry");

/* 文件系统侧计数：挂载、开文件、读写次数、落盘扇区与缓存命中。 */
struct fs_counters { u64 mounts, opens, reads, writes, sectors, hits, misses; };
static struct fs_counters fs_counts;

struct record {
    u64 magic, generation, size;
    u32 base, type;
    u8 padding[512 - 32];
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

/* 4 KiB 块缓存：4 行，轮转替换。写路径 write-through，缓存与磁盘一致。 */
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
            if (r.type > 2) continue;
            u32 base = FS_DATA_BASE + slot * FS_SLOT_SECTORS;
            if (r.type != 0 && (r.size > FS_MAX_SIZE || r.base != base)) continue;
            struct vnode *n = &nodes[slot];
            n->slot = (u16)slot;
            n->base = base;
            n->type = (u16)r.type;
            n->size = r.type ? r.size : 0;
            n->generation = r.generation;
        }
    }
    /* 槽 0 固定为根目录；旧盘或首次挂载时创建。 */
    if (nodes[0].type != 2) {
        u64 generation = nodes[0].generation;
        memset(&nodes[0], 0, sizeof(nodes[0]));
        nodes[0].slot = 0;
        nodes[0].base = FS_DATA_BASE;
        nodes[0].type = 2;
        nodes[0].generation = generation;
        if (persist(&nodes[0])) return -K_EINVAL;
    }
    mounted = true;
    ++fs_counts.mounts;
    return 0;
}

/* 把路径拆成最多 4 段；只接受 /a/b 形式，拒绝结尾斜杠和空段。 */
static int split_path(const char *path, char comps[FS_DEPTH_MAX][28], unsigned *count) {
    if (!path || path[0] != '/') return -K_EINVAL;
    const char *p = path + 1;
    unsigned n = 0;
    if (!*p) { *count = 0; return 0; }
    while (*p) {
        const char *start = p;
        while (*p && *p != '/') ++p;
        usize len = (usize)(p - start);
        if (!len || len > FS_NAME_MAX || n == FS_DEPTH_MAX) return -K_EINVAL;
        memcpy(comps[n], start, len);
        comps[n][len] = 0;
        ++n;
        if (*p == '/') {
            ++p;
            if (!*p) return -K_EINVAL;
        }
    }
    *count = n;
    return 0;
}

static bool dir_lookup(struct vnode *dir, const char *name, u16 *slot, u16 *type) {
    for (usize off = 0; off + sizeof(struct dirent) <= dir->size; off += sizeof(struct dirent)) {
        u64 sector = dir->base + (off / FS_BLOCK_SIZE) * FS_BLOCK_SECTORS;
        u8 *data = cache_get(sector);
        if (!data) return false;
        struct dirent *e = (struct dirent *)(data + off % FS_BLOCK_SIZE);
        if (e->name[0] && !strcmp(e->name, name)) {
            *slot = e->slot;
            *type = e->type;
            return true;
        }
    }
    return false;
}

static bool dir_empty(struct vnode *dir) {
    for (usize off = 0; off + sizeof(struct dirent) <= dir->size; off += sizeof(struct dirent)) {
        u64 sector = dir->base + (off / FS_BLOCK_SIZE) * FS_BLOCK_SECTORS;
        u8 *data = cache_get(sector);
        if (!data) return false;
        struct dirent *e = (struct dirent *)(data + off % FS_BLOCK_SIZE);
        if (e->name[0]) return false;
    }
    return true;
}

static int dir_add(struct vnode *dir, const char *name, u16 slot, u16 type) {
    usize off = dir->size;
    if (off + sizeof(struct dirent) > FS_MAX_SIZE) return -K_ENOSPC;
    u64 sector = dir->base + (off / FS_BLOCK_SIZE) * FS_BLOCK_SECTORS;
    u8 *data = cache_get(sector);
    if (!data) return -K_EINVAL;
    struct dirent *e = (struct dirent *)(data + off % FS_BLOCK_SIZE);
    memset(e, 0, sizeof(*e));
    usize len = strlen(name);
    if (len > FS_NAME_MAX) return -K_EINVAL;
    memcpy(e->name, name, len + 1);
    e->slot = slot;
    e->type = type;
    if (data_write_many(sector, data, FS_BLOCK_SECTORS)) return -K_EINVAL;
    dir->size = off + sizeof(struct dirent);
    return persist(dir) ? -K_EINVAL : 0;
}

static bool dir_remove(struct vnode *dir, const char *name) {
    for (usize off = 0; off + sizeof(struct dirent) <= dir->size; off += sizeof(struct dirent)) {
        u64 sector = dir->base + (off / FS_BLOCK_SIZE) * FS_BLOCK_SECTORS;
        u8 *data = cache_get(sector);
        if (!data) return false;
        struct dirent *e = (struct dirent *)(data + off % FS_BLOCK_SIZE);
        if (e->name[0] && !strcmp(e->name, name)) {
            e->name[0] = 0;
            return data_write_many(sector, data, FS_BLOCK_SECTORS) == 0;
        }
    }
    return false;
}

static struct vnode *alloc_node(u16 type) {
    for (unsigned i = 1; i < FS_SLOTS; ++i) {
        if (nodes[i].type) continue;
        u64 generation = nodes[i].generation;
        struct vnode *n = &nodes[i];
        memset(n, 0, sizeof(*n));
        n->slot = (u16)i;
        n->base = FS_DATA_BASE + i * FS_SLOT_SECTORS;
        n->type = type;
        n->generation = generation;
        cache_invalidate(n->base);
        if (persist(n)) {
            memset(n, 0, sizeof(*n));
            return NULL;
        }
        return n;
    }
    return NULL;
}

static void free_node(struct vnode *n) {
    cache_invalidate(n->base);
    n->type = 0;
    n->size = 0;
    persist(n);
}

/* 沿路径走；create 只对最后一段生效，type 是新节点的类型。 */
static int walk_path(const char *path, bool create, u16 type, struct vnode **result) {
    char comps[FS_DEPTH_MAX][28];
    unsigned count = 0;
    int rc = split_path(path, comps, &count);
    if (rc) return rc;
    struct vnode *cur = &nodes[0];
    if (count == 0) { *result = cur; return 0; }
    for (unsigned i = 0; i < count; ++i) {
        if (cur->type != 2) return -K_EINVAL;
        u16 slot, ctype;
        if (dir_lookup(cur, comps[i], &slot, &ctype)) {
            if (i + 1 == count) { *result = &nodes[slot]; return 0; }
            cur = &nodes[slot];
            continue;
        }
        if (!create || i + 1 != count) return -K_ENOENT;
        struct vnode *node = alloc_node(type);
        if (!node) return -K_ENOSPC;
        rc = dir_add(cur, comps[i], node->slot, type);
        if (rc) { free_node(node); return rc; }
        *result = node;
        return 0;
    }
    return -K_EINVAL;
}

static int open_node(const char *path, struct vnode **result, bool create) {
    if (vfs_init()) return -K_EINVAL;
    ++fs_counts.opens;
    if (!result) return -K_EINVAL;
    *result = NULL;
    struct vnode *node;
    int rc = walk_path(path, create, 1, &node);
    if (rc) return rc;
    if (node->type != 1) return -K_EINVAL;
    *result = node;
    return 0;
}

int vfs_mkdir(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    struct vnode *node;
    int rc = walk_path(path, false, 0, &node);
    if (rc == 0) return node->type == 2 ? 0 : -K_EINVAL;
    return walk_path(path, true, 2, &node);
}

int vfs_unlink(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    char comps[FS_DEPTH_MAX][28];
    unsigned count = 0;
    int rc = split_path(path, comps, &count);
    if (rc || !count) return -K_EINVAL;
    struct vnode *dir = &nodes[0];
    for (unsigned i = 0; i + 1 < count; ++i) {
        u16 slot, type;
        if (dir->type != 2 || !dir_lookup(dir, comps[i], &slot, &type) || type != 2)
            return -K_ENOENT;
        dir = &nodes[slot];
    }
    u16 slot, type;
    if (!dir_lookup(dir, comps[count - 1], &slot, &type)) return -K_ENOENT;
    struct vnode *node = &nodes[slot];
    if (node->type == 2 && !dir_empty(node)) return -K_EINVAL;
    if (!dir_remove(dir, comps[count - 1])) return -K_ENOENT;
    free_node(node);
    return 0;
}

i64 file_read(struct file_handle *f, void *dst, usize len) {
    if (!f || !f->node || f->node->type != 1) return -K_EBADF;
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

i64 file_write(struct file_handle *f, const void *src, usize len) {
    if (!f || !f->node || f->node->type != 1) return -K_EBADF;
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
    if (!f || !f->node || f->node->type != 1) return -K_EBADF;
    if (offset > f->node->size) return -K_EINVAL;
    f->offset = offset;
    return (i64)offset;
}

int vfs_list(const char *path) {
    if (vfs_init()) return -K_EINVAL;
    struct vnode *dir = &nodes[0];
    if (path && path[0]) {
        int rc = walk_path(path, false, 0, &dir);
        if (rc) return rc;
        if (dir->type != 2) return -K_EINVAL;
    }
    bool root = dir == &nodes[0];
    for (usize off = 0; off + sizeof(struct dirent) <= dir->size; off += sizeof(struct dirent)) {
        u64 sector = dir->base + (off / FS_BLOCK_SIZE) * FS_BLOCK_SECTORS;
        u8 *data = cache_get(sector);
        if (!data) return -K_EINVAL;
        struct dirent *e = (struct dirent *)(data + off % FS_BLOCK_SIZE);
        if (!e->name[0]) continue;
        printk("%s%s\n", root ? "/" : "", e->name);
    }
    return 0;
}

int vfs_open(const char *path, struct vnode **result) { return open_node(path, result, true); }
int vfs_lookup(const char *path, struct vnode **result) { return open_node(path, result, false); }
