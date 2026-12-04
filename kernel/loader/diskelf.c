/* 从程序归档寻找目标文件，检查 ELF 头并装载可执行段。 */

#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <loader/observe.h>
#include <mm/page.h>
#include <mm/vm.h>

/* 单核运行，监视器在同步运行命令期间持有计数缓冲区。 */
static struct loader_counts *observer;

void loader_observe(struct loader_counts *counts) {
    observer = counts;
}

/* Read a regular file in the root of the USTAR boot volume. */
struct disk_file { u64 sector, size; };
/* 归档头使用八进制文本表示长度，解码后才能定位下一个条目。 */
static bool octal(const u8 *s, unsigned n, u64 *value) {
    unsigned i = 0;
    while (i < n && s[i] == ' ') ++i;
    unsigned first = i;
    *value = 0;
    while (i < n && s[i] >= '0' && s[i] <= '7')
        *value = *value * 8 + s[i++] - '0';
    if (i == first) return false;
    while (i < n && (!s[i] || s[i] == ' ')) ++i;
    return i == n;
}
static int lookup(const char *name, struct disk_file *file) {
    if (observer) ++observer->lookups;
    u8 h[512];
    usize n = strlen(name);
    if (!n || n >= 100) return -K_EINVAL;
    /* 启动卷只读。仅保留最近一次已校验的普通文件目录项。 */
    static char last_name[100];
    static struct disk_file last_file;
    if (!strcmp(last_name, name)) {
        if (observer) ++observer->cache_hits;
        *file = last_file;
        return 0;
    }
    for (u64 sector = 0; ; ) {
        int rc = block_read(sector, h);
        if (rc) return rc;
        if (observer) ++observer->archive_headers;
        if (!h[0]) return -K_ENOENT;
        u64 size, expected, sum = 0;
        if (memcmp(h + 257, "ustar", 5) || !octal(h + 124, 12, &size) ||
            !octal(h + 148, 8, &expected)) return -K_EINVAL;
        for (usize i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? 32 : h[i];
        if (sum != expected) return -K_EINVAL;
        if (!h[345] && (!h[156] || h[156] == '0') && !h[n] && !memcmp(h, name, n)) {
            *file = (struct disk_file){sector + 1, size};
            last_file = *file;
            memcpy(last_name, name, n + 1);
            return 0;
        }
        sector += 1 + (size + 511) / 512;
    }
}
/* 把文件内字节偏移转换为磁盘扇区及扇区内偏移。 */
static int read_at(const struct disk_file *f, u64 off, void *dst, usize len) {
    if (off > f->size || len > f->size - off) return -K_EINVAL;
    u8 buf[512];
    while (len) {
        int rc = block_read(f->sector + off / 512, buf);
        if (rc) return rc;
        if (observer) ++observer->elf_sectors;
        usize n = 512 - off % 512;
        if (n > len) n = len;
        memcpy(dst, buf + off % 512, n);
        dst = (u8 *)dst + n;
        off += n;
        len -= n;
    }
    return 0;
}
struct elf_header {
    u8 ident[16]; u16 type, machine; u32 version;
    u64 entry, phoff, shoff; u32 flags;
    u16 ehsize, phsize, phnum, shsize, shnum, shstr;
};
struct program_header { u32 type, flags; u64 offset, va, pa, filesz, memsz, align; };
_Static_assert(sizeof(struct elf_header) == 64 && sizeof(struct program_header) == 56, "ELF64 ABI");
/* 先核对归档和 ELF 段边界，再按权限装载代码、初始化可写数据并给出入口。 */
int disk_load_elf(const char *name, u8 *page, uptr base, uptr *entry, unsigned slot, usize *data_size) {
    struct disk_file f;
    int rc = lookup(name, &f);
    if (rc) return rc;
    struct elf_header e;
    rc = read_at(&f, 0, &e, sizeof(e));
    if (rc) return rc;
    if (memcmp(e.ident, "\177ELF\002\001\001", 7) || e.type != 2 || e.machine != 243 ||
        e.version != 1 || e.ehsize != sizeof(e) || e.phsize != sizeof(struct program_header) ||
        !e.phnum || e.phnum > 32 || e.phoff > f.size || e.phnum * e.phsize > f.size - e.phoff)
        return -K_EINVAL;
    bool loaded = false;
    *data_size=0;
    for (unsigned i = 0; i < e.phnum; ++i) {
        struct program_header p;
        rc = read_at(&f, e.phoff + i * e.phsize, &p, sizeof(p));
        if (rc) return rc;
        if (p.type == 2 || p.type == 3) return -K_EINVAL;
        if (p.type != 1) continue;
        if (p.flags==6 && p.va==USER_DATA_BASE) {
            if (*data_size || p.filesz>p.memsz || p.memsz>USER_DATA_PAGES*PAGE_SIZE ||
                p.offset>f.size || p.filesz>f.size-p.offset ||
                (p.align>1 && ((p.align&(p.align-1)) || ((p.va-p.offset)&(p.align-1))))) return -K_EINVAL;
            *data_size=p.memsz;
            usize length = (p.memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1UL);
            usize offset = 0;
            /* 最后一个含文件数据的扇区需要补零。 */
            while (offset < p.filesz) {
                u8 block[512] = {0};
                usize n = p.filesz - offset;
                if (n > sizeof(block)) n = sizeof(block);
                if (read_at(&f, p.offset + offset, block, n) ||
                    block_write(SWAP_SECTOR(slot, 0) + offset / 512, block)) return -K_EINVAL;
                offset += sizeof(block);
            }
            /* 仍然覆盖旧交换槽，将零填充区域按设备缓冲区大小写入。 */
            while (offset < length) {
                usize bytes = length - offset;
                if (bytes > PAGE_BLOCK_SIZE) bytes = PAGE_BLOCK_SIZE;
                if (swap_zero_range(SWAP_SECTOR(slot, 0) + offset / 512, bytes)) return -K_EINVAL;
                offset += bytes;
            }
            continue;
        }
        if (loaded || p.flags != 5 || p.va != base || p.filesz > p.memsz || p.memsz > PAGE_SIZE ||
            e.entry < base || e.entry - base >= p.filesz || (e.entry & 1) ||
            (p.align > 1 && ((p.align & (p.align-1)) || ((p.va-p.offset) & (p.align-1))))) return -K_EINVAL;
        memset(page, 0, PAGE_SIZE);
        rc = read_at(&f, p.offset, page, p.filesz);
        if (rc) return rc;
        loaded = true;
    }
    if (!loaded) return -K_EINVAL;
    if (observer) ++observer->loaded;
    *entry = e.entry;
    return 0;
}
