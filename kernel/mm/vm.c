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
