#include <proc/process.h>
#include <arch/riscv/trap.h>
#include <console/console.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <console/printk.h>
#include <lib/string.h>
#include <mm/vm.h>
#include <mm/page.h>
#include <lib/panic.h>
#include <platform/qemu_virt.h>

#define PTE_V 1UL
#define PTE_R 2UL
#define PTE_W 4UL
#define PTE_X 8UL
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
    for (uptr port = 0x10001000; port <= 0x10008000; port += PAGE_SIZE)
        map_page(port, port, PTE_R | PTE_W);
    map_page(PLATFORM_UART_BASE, PLATFORM_UART_BASE, PTE_R | PTE_W);
    map_page(PLATFORM_TEST_BASE, PLATFORM_TEST_BASE, PTE_R | PTE_W);

    /* 临时别名验证硬件确实翻译了虚拟地址，复用 UART 所在的末级页表，验证后撤销映射。 */
    const uptr alias = PLATFORM_UART_BASE + 9 * PAGE_SIZE;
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
#define PTE_U 16UL

extern const char user_image[], user_image_end[], user_ro_test[];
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

extern const char user_worker[];
static u64 table_entry(const void *page) {
    return (((uptr)page >> 12) << 10) | PTE_V;
}
void select_table(u64 *table) {
    u64 satp = SATP_SV39 | ((uptr)table >> 12);
    __asm__ volatile("sfence.vma; csrw satp,%0; sfence.vma" :: "r"(satp) : "memory");
}
bool prepare_task(struct user_task *t, const u8 *text) {
    t->table = page_alloc(); t->middle = page_alloc(); t->leaf = page_alloc();
    if (!t->table || !t->middle || !t->leaf) return false;
    memcpy(t->table, root, PAGE_SIZE);
    t->table[USER_TEXT >> 30] = table_entry(t->middle);
    t->middle[0] = table_entry(t->leaf);
    t->leaf[0] = table_entry(text) | PTE_U | PTE_R | PTE_X | PTE_A;
    t->leaf[(USER_STACK >> 12) & 511] = table_entry(t->stack) | PTE_U | PTE_R | PTE_W | PTE_A | PTE_D;
    return true;
}
/* 记录一次 run 内的换页行为；vmstat 与 [paging] 行共用这组计数。 */
static struct paging_stats stats;

static void sfence_vma(void) { __asm__ volatile("sfence.vma" ::: "memory"); }

/* 一页 = 8 个 512 B 扇区；一次 virtio 请求完成，替代原来的 8 次轮询。 */
static bool swap_out_page(struct user_task *t, unsigned page, const u8 *frame) {
    if (data_write_many(SWAP_SECTOR(t->slot, page), frame, 8)) return false;
    ++stats.swap_writes;
    return true;
}

static bool swap_in_page(struct user_task *t, unsigned page, u8 *frame) {
    if (data_read_many(SWAP_SECTOR(t->slot, page), frame, 8)) return false;
    ++stats.swap_reads;
    return true;
}

void paging_stats_reset(void) { stats = (struct paging_stats){0}; }

void paging_stats_print(void) {
    printk("[paging] faults=%lu page_ins=%lu dirty_outs=%lu swap_reads=%lu "
           "swap_writes=%lu evictions=%lu\n",
           stats.faults, stats.page_ins, stats.dirty_outs,
           stats.swap_reads, stats.swap_writes, stats.evictions);
}

/* 先查驻留，再走 Clock 扫描；A 位给第二次机会，D 位决定是否写回。 */
u8 *data_page(struct user_task *t,uptr addr) {
    if (addr<USER_DATA_BASE || addr-USER_DATA_BASE>=t->data_size) return NULL;
    unsigned page=(addr-USER_DATA_BASE)/PAGE_SIZE;
    unsigned first=(USER_DATA_BASE>>12)&511;
    u64 *pte=&t->leaf[first+page];
    if (*pte&PTE_V) return (u8 *)((*pte>>10)<<12);
    for (;;) {
        unsigned i=t->hand; t->hand=(i+1)%USER_RESIDENT_PAGES;
        u8 *frame=t->resident[i].frame;
        if (frame) {
            unsigned old=t->resident[i].page;
            u64 *victim=&t->leaf[first+old];
            if (*victim&PTE_A) { *victim &= ~PTE_A; sfence_vma(); continue; }
            if (*victim&PTE_D) {
                if (!swap_out_page(t, old, frame)) return NULL;
                ++stats.dirty_outs;
            }
            *victim=0;
            ++stats.evictions;
            sfence_vma();
        } else {
            frame=page_alloc(); if (!frame) return NULL;
            t->resident[i].frame=frame;
        }
        if (!swap_in_page(t, page, frame)) {
            page_free(frame);
            t->resident[i].frame=NULL;
            t->resident[i].page=0;
            return NULL;
        }
        t->resident[i].page=page;
        *pte=table_entry(frame)|PTE_R|PTE_W|PTE_U|PTE_A;
        ++stats.page_ins;
        sfence_vma();
        return frame;
    }
}

bool handle_data_fault(struct user_task *t, uptr addr) {
    ++stats.faults;
    return data_page(t, addr) != NULL;
}
void release_task(struct user_task *t) {
    for (unsigned i=0;i<USER_RESIDENT_PAGES;++i) {
        if (t->resident[i].frame) page_free(t->resident[i].frame);
        t->resident[i].frame = NULL;
        t->resident[i].page = 0;
    }
    if (t->table) page_free(t->table);
    if (t->middle) page_free(t->middle);
    if (t->leaf) page_free(t->leaf);
    if (t->stack) page_free(t->stack);
    if (t->owned_text) page_free(t->owned_text);
    t->table = t->middle = t->leaf = NULL;
    t->stack = t->owned_text = NULL;
}
struct image_pages {
    u8 *text, *stack;
    u64 *stack_leaf;
};

static void map_user_image(struct image_pages *pages) {
    KASSERT(root[USER_TEXT >> 30] == 0);
    u8 *text = pages->text;
    u8 *stack = pages->stack;
    map_page(USER_TEXT, (uptr)text, PTE_U | PTE_R | PTE_X);
    pages->stack_leaf = map_page(USER_STACK, (uptr)stack, PTE_U | PTE_R | PTE_W);
    __asm__ volatile("sfence.vma; fence.i" ::: "memory");
}

static void load_embedded_image(struct image_pages *pages) {
    pages->text = page_alloc();
    pages->stack = page_alloc();
    KASSERT(pages->text && pages->stack);
    usize size = (uptr)user_image_end - (uptr)user_image;
    KASSERT(size <= PAGE_SIZE);
    memcpy(pages->text, user_image, size);
    map_user_image(pages);
}

static void unload_embedded_image(struct image_pages *pages) {
    usize slot = USER_TEXT >> 30;
    u64 *middle = (u64 *)((root[slot] >> 10) << 12);
    void *bottom = (void *)((middle[0] >> 10) << 12);
    root[slot] = 0;
    __asm__ volatile("sfence.vma" ::: "memory");
    page_free(bottom);
    page_free(middle);
    if (pages->stack) page_free(pages->stack);
    page_free(pages->text);
}

static i64 run_loaded_image(struct image_pages pages, uptr entry, usize data_size) {
    struct user_task task = {.state = PROC_READY, .pid = 1, .stack = pages.stack, .data_size=data_size};
    task.ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
    task.ctx.regs.sepc = entry;
    run_tasks(&task, 1, pages.text);
    pages.stack = NULL; /* Reaped at task exit. */
    unload_embedded_image(&pages);
    return task.status;
}

i64 user_run_hello(void) {
    struct image_pages pages;
    load_embedded_image(&pages);
    return run_loaded_image(pages, USER_TEXT,0);
}

i64 user_run_disk(const char *name) {
    paging_stats_reset();
    usize before=page_free_count();
    struct image_pages pages = { .text = page_alloc() };
    if (!pages.text) return -K_ENOMEM;
    uptr entry;
    usize data_size;
    int rc = disk_load_elf(name, pages.text, USER_TEXT, &entry,0,&data_size);
    if (rc) { page_free(pages.text); return rc; }
    pages.stack = page_alloc();
    if (!pages.stack) { page_free(pages.text); return -K_ENOMEM; }
    map_user_image(&pages);
    i64 status=run_loaded_image(pages,entry,data_size);
    paging_stats_print();
    KASSERT(page_free_count()==before);
    return status;
}

void user_selftest(void) {
    usize before = page_free_count();
    struct image_pages pages;
    load_embedded_image(&pages);
    KASSERT(run_image(pages.text, pages.stack, true) == 0);
    KASSERT(run_image(pages.text, pages.stack, false) == 0);
    struct user_task workers[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        struct user_task *task = &workers[i];
        task->pid = i + 1;
        task->state = PROC_READY;
        task->stack = page_alloc();
        KASSERT(task->stack);
        task->ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
        task->ctx.regs.x[10] = task->pid;
        task->ctx.regs.sepc = USER_TEXT + (uptr)user_worker - (uptr)user_image;
    }
    KASSERT(run_tasks(workers, 2, pages.text) > 0);
    for (unsigned i = 0; i < 2; ++i) {
        KASSERT(workers[i].state == PROC_ZOMBIE);
        KASSERT(workers[i].status == (i64)workers[i].pid);
    }
    printk("[sched] PASS: timer, round robin, private stacks, yield, exit\n");
    unload_embedded_image(&pages);
    KASSERT(page_free_count() == before);
    printk("[user] PASS: read-only fault, write, exit, page reclaim\n");
}

void select_kernel_table(void) { select_table(root); }
