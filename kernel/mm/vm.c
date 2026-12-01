#include <arch/riscv/trap.h>
#include <kernel/console.h>
#include <kernel/stubs.h>
#include <kernel/error.h>
#include <kernel/printk.h>
#include <lib/string.h>
#include <mm/vm.h>
#include <mm/page.h>
#include <kernel/panic.h>
#include <platform/qemu_virt.h>

#define PTE_V 1UL
#define PTE_R 2UL
#define PTE_W 4UL
#define PTE_X 8UL
#define PTE_A 64UL
#define PTE_D 128UL
#define SATP_SV39 (8UL << 60)

extern char __ro_start[], __rw_start[];
static u64 *root;

/* 仅在单 hart 启动阶段建表；所有页表均位于恒等映射的 RAM。 */
static u64 *map_page(uptr va, uptr pa, u64 permissions) {
    u64 *table = root;
    KASSERT((va % PAGE_SIZE) == 0 && (pa % PAGE_SIZE) == 0);
    for (int level = 2; level > 0; --level) {
        usize slot = (va >> (12 + 9 * level)) & 511;
        if (!(table[slot] & PTE_V)) {
            void *child = page_alloc();
            KASSERT(child);
            table[slot] = (((uptr)child >> 12) << 10) | PTE_V;
        }
        KASSERT(!(table[slot] & (PTE_R | PTE_W | PTE_X)));
        table = (u64 *)((table[slot] >> 10) << 12);
    }
    u64 *leaf = &table[(va >> 12) & 511];
    KASSERT(!(*leaf & PTE_V));
    *leaf = ((pa >> 12) << 10) | permissions | PTE_V | PTE_A;
    if (permissions & PTE_W) *leaf |= PTE_D;
    return leaf;
}

bool vm_enabled(void) {
    u64 satp;
    __asm__ volatile("csrr %0, satp" : "=r"(satp));
    return (satp >> 60) == 8;
}

void vm_init(void) {
    root = page_alloc();
    KASSERT(root);
    for (uptr p = PLATFORM_RAM_BASE; p < PLATFORM_RAM_END; p += PAGE_SIZE) {
        u64 perms = PTE_R;
        if (p < (uptr)__ro_start) perms |= PTE_X;
        if (p >= (uptr)__rw_start) perms |= PTE_W;
        map_page(p, p, perms);
    }
    map_page(PLATFORM_UART_BASE, PLATFORM_UART_BASE, PTE_R | PTE_W);
    map_page(PLATFORM_TEST_BASE, PLATFORM_TEST_BASE, PTE_R | PTE_W);

    /* 临时别名验证硬件确实翻译了虚拟地址，复用 UART 所在的末级页表，验证后撤销映射。 */
    const uptr alias = PLATFORM_UART_BASE + PAGE_SIZE;
    volatile u64 *probe = page_alloc();
    KASSERT(probe);
    u64 *leaf = map_page(alias, (uptr)probe, PTE_R | PTE_W);
    u64 satp = SATP_SV39 | ((uptr)root >> 12);
    __asm__ volatile("sfence.vma\n\tcsrw satp, %0\n\tsfence.vma" :: "r"(satp) : "memory");
    KASSERT(vm_enabled());
    *(volatile u64 *)alias = 0x53563339;
    KASSERT(*probe == 0x53563339);
    *leaf = 0;
    __asm__ volatile("sfence.vma" ::: "memory");
    page_free((void *)probe);
}

/* The embedded program owns one otherwise empty 1 GiB root slot. */
#define USER_TEXT 0x40000000UL
#define USER_STACK (USER_TEXT + 2 * PAGE_SIZE)
#define PTE_U 16UL

extern const char user_image[], user_image_end[], user_ro_test[];
struct user_context {
    struct trap_frame regs;
    uptr kernel_sp;
};
_Static_assert(__builtin_offsetof(struct user_context, kernel_sp) == TF_SIZE, "kernel stack offset");
extern void user_step(struct user_context *ctx);

static i64 user_write(const struct trap_frame *f, const u8 *text, const u8 *stack) {
    uptr addr = f->x[11];
    usize len = f->x[12];
    if (f->x[10] != 1) return -K_EINVAL;
    uptr base = addr & ~(PAGE_SIZE - 1);
    const u8 *page = base == USER_TEXT ? text : stack;
    if (base != USER_TEXT && base != USER_STACK) return -K_EINVAL;
    usize offset = addr - base;
    if (len > PAGE_SIZE - offset) return -K_EINVAL;
    for (usize i = 0; i < len; ++i) console_putc(page[offset + i]);
    return (i64)len;
}

static i64 run_image(const u8 *text, const u8 *stack, bool check_ro) {
    struct user_context ctx = {0};
    ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
    ctx.regs.sepc = USER_TEXT;
    if (check_ro) {
        ctx.regs.sepc += (uptr)user_ro_test - (uptr)user_image;
        ctx.regs.x[10] = USER_TEXT;
    }
    for (;;) {
        user_step(&ctx);
        struct trap_frame *f = &ctx.regs;
        KASSERT(!(f->sstatus & (1UL << 8)));
        if (check_ro) {
            KASSERT(f->scause == 15 && f->stval == USER_TEXT);
            KASSERT(f->sepc == USER_TEXT + (uptr)user_ro_test - (uptr)user_image);
            return 0;
        }
        if (f->scause != 8) return -K_EINVAL;
        f->sepc += 4;
        if (f->x[17] == SYS_EXIT) return (i64)f->x[10];
        f->x[10] = f->x[17] == SYS_WRITE ? user_write(f, text, stack) : -K_ENOSYS;
    }
}

void user_selftest(void) {
    usize before = page_free_count();
    usize slot = USER_TEXT >> 30;
    KASSERT(root[slot] == 0);
    u8 *text = page_alloc();
    u8 *stack = page_alloc();
    KASSERT(text && stack);
    usize size = (uptr)user_image_end - (uptr)user_image;
    KASSERT(size <= PAGE_SIZE);
    memcpy(text, user_image, size);
    map_page(USER_TEXT, (uptr)text, PTE_U | PTE_R | PTE_X);
    map_page(USER_STACK, (uptr)stack, PTE_U | PTE_R | PTE_W);
    __asm__ volatile("sfence.vma; fence.i" ::: "memory");
    KASSERT(run_image(text, stack, true) == 0);
    KASSERT(run_image(text, stack, false) == 0);
    u64 *middle = (u64 *)((root[slot] >> 10) << 12);
    void *bottom = (void *)((middle[0] >> 10) << 12);
    root[slot] = 0;
    __asm__ volatile("sfence.vma" ::: "memory");
    page_free(bottom);
    page_free(middle);
    page_free(stack);
    page_free(text);
    KASSERT(page_free_count() == before);
    printk("[user] PASS: read-only fault, write, exit, page reclaim\n");
}
