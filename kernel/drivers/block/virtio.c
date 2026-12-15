#include <drivers/block/disk_bench.h>
/* 驱动 VirtIO 块设备，向程序装载、换页和文件存储提供扇区访问。 */

/* Modern virtio-mmio, split queue, single outstanding request on hart 0. */
#include <compat/stubs.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/page.h>
#include <proc/process.h>

struct descriptor { u64 addr; u32 len; u16 flags, next; };
struct device {
struct descriptor desc[8] __attribute__((aligned(16)));
struct { u16 flags, index, ring[8]; } avail __attribute__((aligned(2)));
volatile struct { u16 flags, index; struct { u32 id, len; } ring[8]; } used __attribute__((aligned(4)));
struct { u32 type, reserved; u64 sector; } request;
u8 data[PAGE_BLOCK_SIZE];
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
/* 协商设备特性并配置队列，之后才能提交块请求。 */
#define PLIC(addr) (*(volatile u32 *)(addr##UL))
#define ENABLE PLIC(0x0c002080)
#define CLAIM PLIC(0x0c201004)
static u64 completions, sleeps;
void block_stats(u64 *irqs, u64 *waits) {
    *irqs = completions;
    *waits = sleeps;
}

/* Kernel runs with global SIE clear. WFI and synchronous claim avoid the
 * check-to-sleep race. MTIP still bounds a lost completion interrupt. */
static int await_used(u16 index) {
    u64 start = now(), saved, pending, signal;
    u64 mask = (1UL << 9) | 2;
    __asm__ volatile("csrrs %0,sie,%1" : "=r"(saved) : "r"(mask) : "memory");
    __asm__ volatile("csrr %0,sip" : "=r"(pending));
    int result = 0;
    for (;;) {
        u32 irq = CLAIM;
        if (irq) {
            volatile u32 *mmio = (volatile u32 *)(0x10000000UL + irq * 4096UL);
            mmio[0x64/4] = mmio[0x60/4] & 3;
            barrier();
            CLAIM = irq;
            ++completions;
        }
        barrier();
        if (dev->used.index != index) break;
        if (now() - start > 20000000) {
            dev->failed = true;
            result = -K_EINVAL;
            break;
        }
        /* Remember every timer signal consumed while waiting, including
         * one delivered during a borrowed user turn. SSIP stays asserted
         * if it arrives between clearing the old bit and entering WFI. */
        __asm__ volatile("csrrci %0,sip,2" : "=r"(signal) :: "memory");
        pending |= signal;
        if (!(pending & 2) && io_dispatch()) continue;
        ++sleeps;
        __asm__ volatile("wfi" ::: "memory");
    }
    __asm__ volatile("csrw sie,%0" :: "r"(saved) : "memory");
    if (pending & 2) __asm__ volatile("csrsi sip,2" ::: "memory");
    return result;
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
    dev->avail.flags = 0;
    barrier();
    REG(0x44) = 1;
    unsigned irq = ((uptr)dev->regs - 0x10000000UL) >> 12;
    ((volatile u32 *)0x0c000000UL)[irq] = 1;
    PLIC(0x0c201000) = 0;
    ENABLE |= 1U << irq;
    barrier();
    REG(0x70) = 15;
    dev->capacity = REG(0x100) | ((u64)REG(0x104) << 32);
    return 0;
fail:
    REG(0x70) |= 128;
    dev->failed = true;
    return -K_EINVAL;
}
/* 把请求头、数据和状态串成描述符链；通知设备后等它归还链，最后检查完成状态。 */
static int transfer(u64 sector, void *buf, bool write, unsigned bytes) {
    if (dev->failed || !buf) return -K_EINVAL;
    if (!dev->regs) { int rc = attach(); if (rc) return rc; }
    if (sector >= dev->capacity || bytes / 512 > dev->capacity - sector || (write && dev->readonly)) return -K_EINVAL;
    dev->request.type = write ? 1 : 0;
    dev->request.sector = sector;
    dev->status = 255;
    if (write && buf != dev->data) memcpy(dev->data, buf, bytes);
    /* 三项描述符依次指向请求头、数据、设备写回的完成状态。 */
    dev->desc[0] = (struct descriptor){(uptr)&dev->request, sizeof(dev->request), 1, 1};
    dev->desc[1] = (struct descriptor){(uptr)dev->data, bytes, write ? 1 : 3, 2};
    dev->desc[2] = (struct descriptor){(uptr)&dev->status, 1, 2, 0};
    u16 index = dev->avail.index;
    dev->avail.ring[index % 8] = 0;
    barrier();
    dev->avail.index = index + 1;
    barrier();
    REG(0x50) = 0;
    if (await_used(index)) return -K_EINVAL;
    barrier();
    if (dev->status || dev->used.ring[index % 8].id) return -K_EINVAL;
    if (!write) memcpy(buf, dev->data, bytes);
    return 0;
}
int block_read(u64 sector, void *buf) {
    dev=&devices[0]; return transfer(sector,buf,false,512);
}
int data_read(u64 sector, void *buf) {
    dev=&devices[1]; return transfer(sector,buf,false,512);
}
int block_write(u64 sector, const void *buf) {
    dev=&devices[1]; return transfer(sector,(void *)buf,true,512);
}

/* 文件系统按数据盘实际容量按需分配，而不是写死容量。 */
u64 data_capacity(void) {
    dev = &devices[1];
    if (dev->failed) return 0;
    if (!dev->regs && attach()) return 0;
    return dev->capacity;
}

/* 4 KiB 整页传输：文件系统数据块与换页共用同一条同步请求路径。 */
int data_transfer_page(u64 sector, void *page, bool write) {
    dev = &devices[1];
    return transfer(sector, page, write, PAGE_SIZE);
}

/* 一次完成两个相邻数据扇区，调用者可在成功后单独提交元数据。 */
int data_write_pair(u64 sector, const void *buffer) {
    dev = &devices[1];
    return transfer(sector, (void *)buffer, true, 2 * 512);
}

/* 换页在数据盘上连续存放八个扇区，一次提交整页。 */
int swap_transfer_page(u64 sector, void *page, bool write) {
    return data_transfer_page(sector, page, write);
}

int swap_read_block(u64 sector, void *base) {
    dev = &devices[1];
    return transfer(sector, base, false, PAGE_BLOCK_SIZE);
}

/* 使用已有设备缓冲区把连续零扇区一次写入。 */
int swap_zero_range(u64 sector, unsigned bytes) {
    dev = &devices[1];
    if (!bytes || bytes % 512 || bytes > sizeof(dev->data)) return -K_EINVAL;
    memset(dev->data, 0, bytes);
    return transfer(sector, dev->data, true, bytes);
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

/* Test-only raw I/O: both exact capacity and a separate scratch signature are mandatory. */
static bool diskbench_scratch_active;
int diskbench_open_scratch(void) {
    static const u8 marker[512] = "EASTOS-DISKBENCH-SCRATCH-V1";
    u8 readback[512];
    diskbench_scratch_active = false;
    dev = &devices[1];
    if (dev->failed) return -K_EINVAL;
    if (!dev->regs) {
        int rc = attach();
        if (rc) return rc;
    }
    if (dev->readonly || dev->capacity != DISKBENCH_CAPACITY) return -K_EINVAL;
    int rc = transfer(DISKBENCH_FIRST - 1, readback, false, sizeof(readback));
    if (rc || memcmp(readback, marker, sizeof(marker))) return -K_EINVAL;
    diskbench_scratch_active = true;
    return 0;
}

int diskbench_scratch_io(u64 sector, void *buf, unsigned bytes, bool write) {
    dev = &devices[1];
    if (!diskbench_scratch_active || !bytes || bytes % 512 || bytes > sizeof(dev->data) ||
        sector < DISKBENCH_FIRST || sector >= DISKBENCH_CAPACITY ||
        bytes / 512 > DISKBENCH_CAPACITY - sector) return -K_EINVAL;
    return transfer(sector, buf, write, bytes);
}

void diskbench_close_scratch(void) { diskbench_scratch_active = false; }
