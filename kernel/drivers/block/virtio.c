/* Modern virtio-mmio, split queue, single outstanding request on hart 0. */
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>

struct descriptor { u64 addr; u32 len; u16 flags, next; };
struct device {
struct descriptor desc[8] __attribute__((aligned(16)));
struct { u16 flags, index, ring[8]; } avail __attribute__((aligned(2)));
volatile struct { u16 flags, index; struct { u32 id, len; } ring[8]; } used __attribute__((aligned(4)));
struct { u32 type, reserved; u64 sector; } request;
/* 一次最多 8 个连续扇区（4 KiB），页面换入/换出和文件系统块都走这里。 */
u8 data[4096];
volatile u8 status;
volatile u32 *regs;
bool readonly, failed;
u64 capacity;
};
static struct device devices[2];
static struct device *dev;
#define REG(offset) dev->regs[(offset) / 4]
static void barrier(void) { __asm__ volatile("fence iorw, iorw" ::: "memory"); }
static u64 now(void) { u64 t; __asm__ volatile("rdtime %0" : "=r"(t)); return t; }
static void queue_address(unsigned reg, uptr addr) {
    REG(reg) = (u32)addr;
    REG(reg + 4) = addr >> 32;
}
static int attach(void) {
    for (uptr base = 0x10001000; base <= 0x10008000; base += 4096) {
        dev->regs = (volatile u32 *)base;
        if (REG(0) == 0x74726976 && REG(4) == 2 && REG(8) == 2) {
            REG(0x14) = 0;
            bool ro = (REG(0x10) & (1U << 5)) != 0;
            if (ro == (dev == &devices[0])) break;
        }
        dev->regs = NULL;
    }
    if (!dev->regs) return -K_ENOENT;
    REG(0x70) = 0;
    barrier();
    REG(0x70) = 3;
    REG(0x14) = 1;
    if (!(REG(0x10) & 1)) goto fail;
    REG(0x24) = 1;
    REG(0x20) = 1; /* VIRTIO_F_VERSION_1 */
    REG(0x14) = 0;
    u32 features = REG(0x10) & (1U << 5);
    dev->readonly = features != 0;
    REG(0x24) = 0;
    REG(0x20) = features;
    REG(0x70) = 11;
    if (!(REG(0x70) & 8)) goto fail;
    REG(0x30) = 0;
    if (REG(0x34) < 8 || REG(0x44)) goto fail;
    REG(0x38) = 8;
    queue_address(0x80, (uptr)dev->desc);
    queue_address(0x90, (uptr)&dev->avail);
    queue_address(0xa0, (uptr)&dev->used);
    dev->avail.flags = 1;
    barrier();
    REG(0x44) = 1;
    REG(0x70) = 15;
    dev->capacity = REG(0x100) | ((u64)REG(0x104) << 32);
    return 0;
fail:
    REG(0x70) |= 128;
    dev->failed = true;
    return -K_EINVAL;
}
static int transfer(u64 sector, void *buf, bool write, unsigned sectors) {
    if (dev->failed || !buf || !sectors || sectors > 8) return -K_EINVAL;
    if (!dev->regs) { int rc = attach(); if (rc) return rc; }
    if (sector >= dev->capacity || sectors > dev->capacity - sector ||
        (write && dev->readonly)) return -K_EINVAL;
    unsigned bytes = sectors * 512;
    dev->request.type = write ? 1 : 0;
    dev->request.sector = sector;
    dev->status = 255;
    if (write) memcpy(dev->data, buf, bytes);
    dev->desc[0] = (struct descriptor){(uptr)&dev->request, sizeof(dev->request), 1, 1};
    dev->desc[1] = (struct descriptor){(uptr)dev->data, bytes, write ? 1 : 3, 2};
    dev->desc[2] = (struct descriptor){(uptr)&dev->status, 1, 2, 0};
    u16 index = dev->avail.index;
    dev->avail.ring[index % 8] = 0;
    barrier();
    dev->avail.index = index + 1;
    barrier();
    REG(0x50) = 0;
    u64 start = now();
    while (dev->used.index == index) {
        if (now() - start > 20000000) { dev->failed = true; return -K_EINVAL; }
    }
    barrier();
    if (dev->status || dev->used.ring[index % 8].id) return -K_EINVAL;
    if (!write) memcpy(buf, dev->data, bytes);
    return 0;
}
int block_read(u64 sector, void *buf) {
    dev=&devices[0]; return transfer(sector,buf,false,1);
}
int block_read_many(u64 sector, void *buf, unsigned sectors) {
    dev=&devices[0]; return transfer(sector,buf,false,sectors);
}
int data_read(u64 sector, void *buf) {
    dev=&devices[1]; return transfer(sector,buf,false,1);
}
int data_read_many(u64 sector, void *buf, unsigned sectors) {
    dev=&devices[1]; return transfer(sector,buf,false,sectors);
}
int block_write(u64 sector, const void *buf) {
    dev=&devices[1]; return transfer(sector,(void *)buf,true,1);
}
int data_write_many(u64 sector, const void *buf, unsigned sectors) {
    dev=&devices[1]; return transfer(sector,(void *)buf,true,sectors);
}

#ifdef EASTOS_COMPARE_RAW
#include <drivers/block/compare_disk.h>
int compare_disk_capacity(u64 *out) {
    if (!out) return -K_EINVAL;
    dev = &devices[1];
    if (dev->failed || (!dev->regs && attach()) || dev->readonly) return -K_EINVAL;
    *out = dev->capacity;
    return 0;
}
#endif
