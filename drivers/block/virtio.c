/* Modern virtio-mmio, split queue, single outstanding request on hart 0. */
#include <kernel/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>

struct descriptor { u64 addr; u32 len; u16 flags, next; };
static struct descriptor desc[8] __attribute__((aligned(16)));
static struct { u16 flags, index, ring[8]; } avail __attribute__((aligned(2)));
static volatile struct { u16 flags, index; struct { u32 id, len; } ring[8]; } used __attribute__((aligned(4)));
static struct { u32 type, reserved; u64 sector; } request;
static u8 data[512];
static volatile u8 status;
static volatile u32 *regs;
static bool readonly, failed;
static u64 capacity;
#define REG(offset) regs[(offset) / 4]
static void barrier(void) { __asm__ volatile("fence iorw, iorw" ::: "memory"); }
static u64 now(void) { u64 t; __asm__ volatile("rdtime %0" : "=r"(t)); return t; }
static void queue_address(unsigned reg, uptr addr) {
    REG(reg) = (u32)addr;
    REG(reg + 4) = addr >> 32;
}
static int attach(void) {
    for (uptr base = 0x10001000; base <= 0x10008000; base += 4096) {
        regs = (volatile u32 *)base;
        if (REG(0) == 0x74726976 && REG(4) == 2 && REG(8) == 2) break;
        regs = NULL;
    }
    if (!regs) return -K_ENOENT;
    REG(0x70) = 0;
    barrier();
    REG(0x70) = 3;
    REG(0x14) = 1;
    if (!(REG(0x10) & 1)) goto fail;
    REG(0x24) = 1;
    REG(0x20) = 1; /* VIRTIO_F_VERSION_1 */
    REG(0x14) = 0;
    u32 features = REG(0x10) & (1U << 5);
    readonly = features != 0;
    REG(0x24) = 0;
    REG(0x20) = features;
    REG(0x70) = 11;
    if (!(REG(0x70) & 8)) goto fail;
    REG(0x30) = 0;
    if (REG(0x34) < 8 || REG(0x44)) goto fail;
    REG(0x38) = 8;
    queue_address(0x80, (uptr)desc);
    queue_address(0x90, (uptr)&avail);
    queue_address(0xa0, (uptr)&used);
    avail.flags = 1;
    barrier();
    REG(0x44) = 1;
    REG(0x70) = 15;
    capacity = REG(0x100) | ((u64)REG(0x104) << 32);
    return 0;
fail:
    REG(0x70) |= 128;
    failed = true;
    return -K_EINVAL;
}
static int transfer(u64 sector, void *buf, bool write) {
    if (failed || !buf) return -K_EINVAL;
    if (!regs) { int rc = attach(); if (rc) return rc; }
    if (sector >= capacity || (write && readonly)) return -K_EINVAL;
    request.type = write ? 1 : 0;
    request.sector = sector;
    status = 255;
    if (write) memcpy(data, buf, sizeof(data));
    desc[0] = (struct descriptor){(uptr)&request, sizeof(request), 1, 1};
    desc[1] = (struct descriptor){(uptr)data, sizeof(data), write ? 1 : 3, 2};
    desc[2] = (struct descriptor){(uptr)&status, 1, 2, 0};
    u16 index = avail.index;
    avail.ring[index % 8] = 0;
    barrier();
    avail.index = index + 1;
    barrier();
    REG(0x50) = 0;
    u64 start = now();
    while (used.index == index) {
        if (now() - start > 20000000) { failed = true; return -K_EINVAL; }
    }
    barrier();
    if (status || used.ring[index % 8].id) return -K_EINVAL;
    if (!write) memcpy(buf, data, sizeof(data));
    return 0;
}
int block_read(u64 sector, void *buf) { return transfer(sector, buf, false); }
int block_write(u64 sector, const void *buf) { return transfer(sector, (void *)buf, true); }
