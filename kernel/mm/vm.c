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

extern const char user_worker[];
struct user_task {
    struct user_context ctx;
    u8 *stack;
    struct file_handle files[4];
    unsigned pid;
    enum process_state state;
    i64 status;
};

static i64 task_io(struct user_task *task, const u8 *text) {
    struct trap_frame *f = &task->ctx.regs;
    u64 call = f->x[17];
    if (call == SYS_GETPID) return task->pid;
    if (call == SYS_WRITE && f->x[10] == 1) return user_write(f, text, task->stack);
    if (call == SYS_OPEN) {
        uptr addr = f->x[10];
        uptr base = addr & ~(PAGE_SIZE - 1UL);
        if (base != USER_TEXT && base != USER_STACK) return -K_EINVAL;
        const u8 *page = base == USER_TEXT ? text : task->stack;
        usize off = addr - base;
        char path[32];
        for (usize i = 0; i < sizeof(path) && off + i < PAGE_SIZE; ++i) {
            path[i] = page[off+i];
            if (path[i]) continue;
            for (unsigned k = 0; k < 4; ++k) {
                if (task->files[k].node) continue;
                int rc = vfs_open(path, &task->files[k].node);
                task->files[k].offset = 0;
                return rc ? rc : (int)k + 3;
            }
            return -K_ENOSPC;
        }
        return -K_EINVAL;
    }
    if (call != SYS_CLOSE && call != SYS_READ && call != SYS_WRITE) return -K_ENOSYS;
    u64 fd = f->x[10];
    if (fd < 3 || fd >= 7 || !task->files[fd-3].node) return -K_EBADF;
    struct file_handle *file = &task->files[fd-3];
    if (call == SYS_CLOSE) {
        *file = (struct file_handle){0};
        return 0;
    }
    uptr addr = f->x[11];
    uptr base = addr & ~(PAGE_SIZE - 1UL);
    usize off = addr - base, len = f->x[12];
    if (len > PAGE_SIZE - off) return -K_EINVAL;
    if (base == USER_TEXT && call == SYS_WRITE) return file_write(file, text + off, len);
    if (base != USER_STACK) return -K_EINVAL;
    if (call == SYS_READ) return file_read(file, task->stack + off, len);
    return file_write(file, task->stack + off, len);
}

/* One immutable image, one private writable stack mapping per runnable task. */
static unsigned run_tasks(struct user_task *tasks, usize count, u64 *stack_leaf,
                          const u8 *text) {
    usize live = count;
    unsigned preemptions = 0;
    __asm__ volatile("csrci sip, 2; csrsi sie, 2" ::: "memory");
    while (live) {
        for (usize i = 0; i < count; ++i) {
            struct user_task *task = &tasks[i];
            if (task->state != PROC_READY) continue;
            task->state = PROC_RUNNING;
            *stack_leaf = (((uptr)task->stack >> 12) << 10) |
                PTE_V | PTE_U | PTE_R | PTE_W | PTE_A | PTE_D;
            __asm__ volatile("sfence.vma" ::: "memory");
            struct trap_frame *f = &task->ctx.regs;
            while (task->state == PROC_RUNNING) {
                user_step(&task->ctx);
                if (f->scause == ((1UL << 63) | 1)) {
                    __asm__ volatile("csrci sip, 2" ::: "memory");
                    ++preemptions;
                    task->state = PROC_READY;
                    continue;
                }
                if (f->scause == 8) {
                    f->sepc += 4;
                    if (f->x[17] == SYS_YIELD) {
                        f->x[10] = 0;
                        task->state = PROC_READY;
                        continue;
                    }
                    if (f->x[17] != SYS_EXIT) {
                        f->x[10] = task_io(task, text);
                        continue;
                    }
                    task->status = (i64)f->x[10];
                } else {
                    task->status = -K_EINVAL;
                }
                task->state = PROC_ZOMBIE;
                *stack_leaf = 0;
                __asm__ volatile("sfence.vma" ::: "memory");
                page_free(task->stack);
                task->stack = NULL;
                --live;
            }
        }
    }
    __asm__ volatile("csrci sie, 2; csrci sip, 2" ::: "memory");
    return preemptions;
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

static i64 run_loaded_image(struct image_pages pages, uptr entry) {
    struct user_task task = {.state = PROC_READY, .pid = 1, .stack = pages.stack};
    task.ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
    task.ctx.regs.sepc = entry;
    run_tasks(&task, 1, pages.stack_leaf, pages.text);
    pages.stack = NULL; /* Reaped at task exit. */
    unload_embedded_image(&pages);
    return task.status;
}

i64 user_run_hello(void) {
    struct image_pages pages;
    load_embedded_image(&pages);
    return run_loaded_image(pages, USER_TEXT);
}

i64 user_run_disk(const char *name) {
    struct image_pages pages = { .text = page_alloc() };
    if (!pages.text) return -K_ENOMEM;
    uptr entry;
    int rc = disk_load_elf(name, pages.text, USER_TEXT, &entry);
    if (rc) { page_free(pages.text); return rc; }
    pages.stack = page_alloc();
    if (!pages.stack) { page_free(pages.text); return -K_ENOMEM; }
    map_user_image(&pages);
    return run_loaded_image(pages, entry);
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
    KASSERT(run_tasks(workers, 2, pages.stack_leaf, pages.text) > 0);
    for (unsigned i = 0; i < 2; ++i) {
        KASSERT(workers[i].state == PROC_ZOMBIE);
        KASSERT(workers[i].status == (i64)workers[i].pid);
    }
    printk("[sched] PASS: timer, round robin, private stacks, yield, exit\n");
    unload_embedded_image(&pages);
    KASSERT(page_free_count() == before);
    printk("[user] PASS: read-only fault, write, exit, page reclaim\n");
}
