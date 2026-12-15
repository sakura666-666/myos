/* 建立 Sv39 地址映射与访问权限，装配用户地址空间，并处理可换页数据。 */

#include <proc/process.h>
#include <arch/riscv/trap.h>
#include <console/console.h>
#include <compat/stubs.h>
#include <kernel/error.h>
#include <console/printk.h>
#include <lib/string.h>
#include <mm/vm.h>
#include <mm/page.h>
#include <mm/mem_bench.h>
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
/* 沿虚拟页号找到叶项，把物理页号和访问权限编码进页表。 */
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

/* 先建立内核运行所需映射，再启用 Sv39；切换前后当前指令和栈都要可达。 */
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
    /* virt PLIC priority, S-mode enables and claim/complete (hart 0). */
    map_page(0x0c000000,0x0c000000,PTE_R|PTE_W);
    map_page(0x0c002000,0x0c002000,PTE_R|PTE_W);
    map_page(0x0c201000,0x0c201000,PTE_R|PTE_W);
    map_page(PLATFORM_UART_BASE, PLATFORM_UART_BASE, PTE_R | PTE_W);
    map_page(PLATFORM_TEST_BASE, PLATFORM_TEST_BASE, PTE_R | PTE_W);
    map_page(0x02000000UL,0x02000000UL,PTE_R|PTE_W);
    map_page(0x02004000UL, 0x02004000UL, PTE_R | PTE_W);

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

extern const char user_worker[], user_sched_worker[];
static u64 table_entry(const void *page) {
    return (((uptr)page >> 12) << 10) | PTE_V;
}
/* 统计范围是一次 run 及其派生的子进程。 */
#define GROUP_PAGES (PAGE_BLOCK_SIZE / PAGE_SIZE)
#define SEQUENTIAL_THRESHOLD 4
_Static_assert((USER_DATA_BASE % PAGE_BLOCK_SIZE) == 0, "user data must be group-aligned");
_Static_assert(((USER_DATA_BASE >> 12) & 511) + USER_DATA_PAGES <= 512,
               "user data must fit its leaf page table");

static struct paging_stats {
    unsigned faults, page_ins, dirty_outs, swap_requests, table_switches;
    unsigned groups, group_fallbacks;
    unsigned already_mapped, insufficient_slots, block_unavailable, group_read_errors;
} stats;

/* 测试快照只在显式监视命令期间采集；串口输出移到所有任务退出后。 */
#define MEM_OBSERVE_EVENTS 96
static struct {
    bool active, single_page_only, overflow;
    unsigned count;
    struct {
        struct mem_observation value;
        u64 tick, tag;
        unsigned pid;
        bool exit;
    } events[MEM_OBSERVE_EVENTS];
} mem_observe;

static bool reclaim_active;
static unsigned backing_owners, peak_backing_owners;

static unsigned count_backing_owners(void) {
    unsigned count = 0;
    for (unsigned mask = backing_owners; mask; mask >>= 1) count += mask & 1U;
    return count;
}

/* 磁盘按进程槽固定划分，不分配独立的交换槽来装一页。记录的是活动所有者。 */
unsigned unused_backing(void) {
    for (unsigned i=0;i<USER_TASK_LIMIT;++i)
        if (!(backing_owners & (1U<<i))) return i;
    return USER_TASK_LIMIT;
}

void claim_task_backing(struct user_task *t) {
    KASSERT(t->backing < 8 && !t->owns_backing);
    unsigned bit = 1U << t->backing;
    KASSERT(!(backing_owners & bit));
    backing_owners |= bit;
    t->owns_backing = true;
    if (reclaim_active) {
        unsigned count = count_backing_owners();
        if (count > peak_backing_owners) peak_backing_owners = count;
    }
}

static void mem_observe_access(struct user_task *t, unsigned resident_index, u64 pte, bool leaving) {
    if (!t->resident[resident_index].speculative) return;
    if (pte & PTE_A) {
        ++t->observation.useful;
        t->resident[resident_index].speculative = false;
    } else if (leaving) {
        ++t->observation.wasted;
        t->resident[resident_index].speculative = false;
    }
}

static void mem_observe_scan(struct user_task *t, bool leaving) {
    unsigned first = (USER_DATA_BASE >> 12) & 511;
    if (!t->leaf) return;
    for (unsigned i = 0; i < USER_RESIDENT_PAGES; ++i)
        if (t->resident[i].frame && t->resident[i].speculative)
            mem_observe_access(t, i, t->leaf[first + t->resident[i].page], leaving);
}

static i64 mem_observe_record(struct user_task *t, u64 tag, bool exit) {
    u64 tick = mem_bench_tick();
    mem_observe_scan(t, exit);
    if (mem_observe.count == MEM_OBSERVE_EVENTS) {
        mem_observe.overflow = true;
        return -K_ENOSPC;
    }
    unsigned i = mem_observe.count++;
    mem_observe.events[i].value = t->observation;
    mem_observe.events[i].tick = tick;
    mem_observe.events[i].tag = tag;
    mem_observe.events[i].pid = t->pid;
    mem_observe.events[i].exit = exit;
    return 0;
}

i64 mem_observe_mark(struct user_task *t, u64 tag) {
    if (!mem_observe.active || reclaim_active) return -K_ENOSYS;
    return mem_observe_record(t, tag, false);
}

/* 只查询已有 PTE；绝不创建映射或改变 A/D。 */
i64 mem_check_residency(const struct user_task *t, uptr addr) {
    if (!mem_observe.active && !reclaim_active) return -K_ENOSYS;
    if (addr < USER_DATA_BASE || addr - USER_DATA_BASE >= t->data_size) return -K_EINVAL;
    return !(t->leaf[(addr >> 12) & 511] & PTE_V);
}

static void mem_observe_read(struct user_task *t, usize bytes) {
    if (mem_observe.active) {
        ++t->observation.read_req;
        t->observation.read_bytes += bytes;
    }
}

/* 各地址空间复用 ASID 0，写入新根后刷新旧翻译，再继续访问内存。 */
void select_table(u64 *table) {
    ++stats.table_switches;
    u64 satp = SATP_SV39 | ((uptr)table >> 12);
    __asm__ volatile("csrw satp,%0; sfence.vma" :: "r"(satp) : "memory");
}
/* 给任务安装自己的页表层级，并分别设置用户代码和栈的权限。 */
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
/* 先读整块，成功后一次发布映射。槽满时仅挑选未访问且干净的冷页回收，不触发脏页写回或伤害热集。 */
static bool read_page_group(struct user_task *t, unsigned page) {
    unsigned first = (USER_DATA_BASE >> 12) & 511;
    unsigned slots[GROUP_PAGES];
    unsigned free_count = 0;
    for (unsigned j = 0; j < GROUP_PAGES; ++j)
        if (t->leaf[first + page + j] & PTE_V) {
            ++stats.already_mapped;
            if (mem_observe.active) ++t->observation.already_mapped;
            return false;
        }
    for (unsigned i = 0; i < USER_RESIDENT_PAGES && free_count < GROUP_PAGES; ++i)
        if (!t->resident[i].frame) slots[free_count++] = i;
    unsigned pos = t->hand;
    unsigned scanned = 0;
    while (free_count < GROUP_PAGES && scanned < USER_RESIDENT_PAGES) {
        if (t->resident[pos].frame) {
            u64 victim = t->leaf[first + t->resident[pos].page];
            if (!(victim & (PTE_A | PTE_D))) slots[free_count++] = pos;
        }
        pos = (pos + 1) % USER_RESIDENT_PAGES;
        ++scanned;
    }
    if (free_count != GROUP_PAGES) {
        ++stats.insufficient_slots;
        if (mem_observe.active) ++t->observation.insufficient_slots;
        return false;
    }

    u8 *block = page_alloc_block();
    if (!block) {
        ++stats.block_unavailable;
        if (mem_observe.active) ++t->observation.block_unavailable;
        return false;
    }
    ++stats.swap_requests;
    mem_observe_read(t, PAGE_BLOCK_SIZE);
    if (swap_read_block(SWAP_SECTOR(t->backing, page), block)) {
        ++stats.group_read_errors;
        page_free_block(block);
        return false;
    }
    page_split_block(block);
    for (unsigned j = 0; j < GROUP_PAGES; ++j) {
        unsigned s = slots[j];
        if (t->resident[s].frame) {
            u64 *victim = &t->leaf[first + t->resident[s].page];
            if (mem_observe.active) mem_observe_access(t, s, *victim, true);
            *victim = 0;
            page_free(t->resident[s].frame);
        }
        u8 *frame = block + j * PAGE_SIZE;
        t->resident[s].frame = frame;
        t->resident[s].page = page + j;
        t->resident[s].speculative = mem_observe.active && j != 0;
        /* 预读页由硬件在实际访问时设置 A 位，Clock 仍能独立回收。 */
        t->leaf[first + page + j] = table_entry(frame) | PTE_R | PTE_W | PTE_U;
    }
    if (scanned) t->hand = pos;
    if (mem_observe.active) {
        t->observation.prefetched += GROUP_PAGES - 1;
        ++t->observation.groups;
    }
    stats.page_ins += GROUP_PAGES;
    ++stats.groups;
    return true;
}

/* 只观察用户 CPU 发出的缺页，系统调用主动复制缓冲区时沿用单页路径。 */
/* 仅在显式运行内存基准时启用，不给普通缺页加计时读指令。 */
static struct {
    bool active, handling_fault;
    struct mem_latency no_swap, with_swap;
    unsigned failed, peak_pages, peak_pid;
} mem_profile;

static void mem_profile_resident(const struct user_task *t) {
    unsigned live = 0;
    for (unsigned i = 0; i < USER_RESIDENT_PAGES; ++i)
        if (t->resident[i].frame) ++live;
    if (live > mem_profile.peak_pages) {
        mem_profile.peak_pages = live;
        mem_profile.peak_pid = t->pid;
    }
}

/* Anonymous mappings reserve VA first. Only touched pages consume frames. */
static void drop_private(struct user_task *t, uptr addr) {
    u64 *pte=&t->leaf[(addr>>12)&511];
    if (*pte & PTE_V) {
        void *p=(void *)((*pte>>10)<<12);
        *pte=0;
        page_free(p);
    }
}

i64 map_private(struct user_task *t, uptr addr, usize bytes, bool remove) {
    if (!bytes || bytes>MAP_PAGES*PAGE_SIZE) return -K_EINVAL;
    unsigned n=(bytes+PAGE_SIZE-1)/PAGE_SIZE;
    if (remove) {
        if (addr<MAP_BASE || addr>MAP_BASE+(MAP_PAGES-n)*PAGE_SIZE ||
            (addr & (PAGE_SIZE-1))) return -K_EINVAL;
        unsigned start=(addr-MAP_BASE)/PAGE_SIZE;
        for (unsigned i=0;i<n;++i)
            if (!t->mapped[start+i]) return -K_EINVAL;
        for (unsigned i=0;i<n;++i) {
            drop_private(t,addr+i*PAGE_SIZE);
            t->mapped[start+i]=false;
        }
        return 0;
    }
    unsigned run=0;
    for (unsigned i=0;i<MAP_PAGES;++i) {
        run=t->mapped[i] ? 0 : run+1;
        if (run==n) {
            unsigned start=i+1-n;
            for (unsigned j=0;j<n;++j) t->mapped[start+j]=true;
            return MAP_BASE+start*PAGE_SIZE;
        }
    }
    return -K_ENOMEM;
}

bool private_range(struct user_task *t, uptr addr) {
    if (addr>=MAP_BASE && addr<MAP_BASE+MAP_PAGES*PAGE_SIZE)
        return t->mapped[(addr-MAP_BASE)/PAGE_SIZE];
    return addr<USER_STACK && addr>=USER_STACK-(STACK_LIMIT-1)*PAGE_SIZE &&
           addr>=USER_STACK-(t->stack_extra+1)*PAGE_SIZE;
}

u8 *private_page(struct user_task *t, uptr addr) {
    if (!private_range(t,addr)) return NULL;
    u64 *pte=&t->leaf[(addr>>12)&511];
    if (*pte & PTE_V) return (u8 *)((*pte>>10)<<12);
    u8 *p=page_alloc();
    if (!p) return NULL;
    *pte=table_entry(p)|PTE_U|PTE_R|PTE_W|PTE_A|PTE_D;
    if (addr>=USER_STACK-(STACK_LIMIT-1)*PAGE_SIZE) ++t->stack_extra;
    return p;
}

static bool resolve_data_fault(struct user_task *t, uptr addr) {
    ++stats.faults;
    if (private_range(t,addr)) return private_page(t,addr)!=NULL;
    if (addr < USER_DATA_BASE || addr - USER_DATA_BASE >= t->data_size) return false;
    unsigned page = (addr - USER_DATA_BASE) / PAGE_SIZE;
    if (mem_observe.active) ++t->observation.faults;
    bool sequential = t->sequential_faults && page == t->last_fault_page + 1;
    bool group_candidate = sequential && t->sequential_faults >= SEQUENTIAL_THRESHOLD &&
                           page % GROUP_PAGES == 0 &&
                           (page + GROUP_PAGES) * PAGE_SIZE <= t->data_size;
    t->sequential_faults = sequential ? t->sequential_faults + 1 : 1;
    t->last_fault_page = page;
    if (group_candidate && !mem_observe.single_page_only) {
        if (read_page_group(t, page)) return true;
        ++stats.group_fallbacks;
    }
    return data_page(t, addr) != NULL;
}

bool handle_data_fault(struct user_task *t, uptr addr) {
    if (!mem_profile.active) return resolve_data_fault(t, addr);
    unsigned requests = stats.swap_requests;
    mem_profile.handling_fault = true;
    u64 start = mem_bench_tick();
    bool ok = resolve_data_fault(t, addr);
    u64 end = mem_bench_tick();
    mem_profile.handling_fault = false;

    if (!ok) {
        ++mem_profile.failed;
        return false;
    }
    struct mem_latency *latency = stats.swap_requests == requests
        ? &mem_profile.no_swap : &mem_profile.with_swap;
    mem_latency_add(latency, end - start);
    mem_profile_resident(t);
    return true;
}

/* 先检查地址是否落在本进程数据段。命中直接返回物理页；缺页才进入 Clock 扫描。 */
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
            /* A 位记录近期访问。第一次扫到时清位，再给它一次留在内存中的机会。 */
            if (mem_observe.active && (*victim & PTE_A))
                mem_observe_access(t, i, *victim, false);
            if (*victim&PTE_A) { *victim &= ~PTE_A; continue; }
            /* D 位表示页被写过。等整页写回成功，才能撤销映射并复用页框。 */
            if (*victim&PTE_D) {
                ++stats.swap_requests;
                if (swap_transfer_page(SWAP_SECTOR(t->backing,old), frame, true)) return NULL;
                ++stats.dirty_outs;
            }
            if (mem_observe.active) mem_observe_access(t, i, *victim, true);
            *victim=0;
        } else {
            frame=page_alloc(); if (!frame) return NULL;
            t->resident[i].frame=frame;
        }
        ++stats.swap_requests;
        mem_observe_read(t, PAGE_SIZE);
        if (swap_transfer_page(SWAP_SECTOR(t->backing,page), frame, false)) {
            page_free(frame);
            t->resident[i].frame = NULL;
            return NULL;
        }
        /* 整页读取成功后才发布新映射；失败时上面的路径归还页框。 */
        ++stats.page_ins;
        t->resident[i].page=page;
        *pte=table_entry(frame)|PTE_R|PTE_W|PTE_U|PTE_A;
        // 系统调用 copy-in/out 也可能直接建立数据映射。
        if (mem_profile.active && !mem_profile.handling_fault) mem_profile_resident(t);
        return frame;
    }
}
/* 归还此任务持有的驻留页，避免后续复用任务槽时泄漏物理内存。 */
/* Snapshot the stopped parent without evicting its dirty resident pages.
 * A failed copy only touches the unpublished child's private backing slot. */
int copy_space(struct user_task *dst,struct user_task *src) {
    memcpy(dst->stack,src->stack,PAGE_SIZE);
    memcpy(dst->mapped,src->mapped,sizeof(src->mapped));
    for (unsigned i=1;i<=src->stack_extra;++i) {
        uptr va=USER_STACK-i*PAGE_SIZE;
        u8 *page=private_page(dst,va);
        if (!page) return -K_ENOMEM;
        memcpy(page,private_page(src,va),PAGE_SIZE);
    }
    for (unsigned i=0;i<MAP_PAGES;++i) {
        uptr va=MAP_BASE+i*PAGE_SIZE;
        u64 pte=src->leaf[(va>>12)&511];
        if (!(pte&PTE_V)) continue;
        u8 *page=private_page(dst,va);
        if (!page) return -K_ENOMEM;
        memcpy(page,(void *)((pte>>10)<<12),PAGE_SIZE);
    }
    dst->data_size=src->data_size;
    if (!src->data_size) return 0;
    u8 *scratch=page_alloc();
    if (!scratch) return -K_ENOMEM;
    int rc=0;
    for (unsigned i=0;i*PAGE_SIZE<src->data_size;++i) {
        u64 pte=src->leaf[((USER_DATA_BASE>>12)&511)+i];
        void *p=scratch;
        if (pte&PTE_V) p=(void *)((pte>>10)<<12);
        else if (swap_transfer_page(SWAP_SECTOR(src->backing,i),p,false)) {
            rc=-K_EINVAL; break;
        }
        if (swap_transfer_page(SWAP_SECTOR(dst->backing,i),p,true)) {
            rc=-K_EINVAL; break;
        }
    }
    page_free(scratch);
    return rc;
}

void release_task(struct user_task *t) {
    /* 进程没 close 就退出时由内核代关句柄：既防止句柄泄漏，也完成 unlink 的延迟回收。 */
    close_files(t);
    if (mem_observe.active && t->owns_backing) (void)mem_observe_record(t, 0, true);
    if (t->owns_backing) {
        unsigned bit = 1U << t->backing;
        KASSERT(backing_owners & bit);
        backing_owners &= ~bit;
        t->owns_backing = false;
    }
    for (unsigned i=0;i<USER_RESIDENT_PAGES;++i) if (t->resident[i].frame) page_free(t->resident[i].frame);
    for (unsigned i=0;i<MAP_PAGES;++i)
        if (t->mapped[i]) drop_private(t,MAP_BASE+i*PAGE_SIZE);
    for (unsigned i=1;i<=t->stack_extra;++i)
        drop_private(t,USER_STACK-i*PAGE_SIZE);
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

/* 从装载器给出的入口和数据段长度构造首个任务，再交给调度器。 */
static i64 run_loaded_image(struct image_pages pages, uptr entry, usize data_size, bool disk_backing) {
    struct user_task task = {.state = PROC_READY, .pid = 1, .stack = pages.stack, .data_size=data_size};
    if (disk_backing) claim_task_backing(&task);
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
    return run_loaded_image(pages, USER_TEXT, 0, false);
}

/* 保存空闲页基线，装载 ELF 并启动任务，退出后核对回收数量。 */
i64 user_run_disk(const char *name) {
    cache_trim();
    stats = (struct paging_stats){0};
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
    i64 status=run_loaded_image(pages, entry, data_size, true);
    if (!reclaim_active) KASSERT(page_free_count() == before);
    u64 h,m,e,r;
    cache_stats(&h,&m,&e,&r);
    printk("[cache] hits=%lu misses=%lu evictions=%lu returned=%lu\n",h,m,e,r);
    u64 irqs, waits;
    block_stats(&irqs,&waits);
    printk("[runtime] worker=%lu irq=%lu wfi=%lu io_turns=%lu\n",worker_count(),irqs,waits,io_turns());
    printk("[paging] faults=%u page_ins=%u dirty_outs=%u swap_requests=%u table_switches=%u groups=%u group_fallbacks=%u "
           "already_mapped=%u insufficient_slots=%u block_unavailable=%u group_read_errors=%u\n",
           stats.faults, stats.page_ins, stats.dirty_outs, stats.swap_requests, stats.table_switches,
           stats.groups, stats.group_fallbacks, stats.already_mapped, stats.insufficient_slots,
           stats.block_unavailable, stats.group_read_errors);
    return status;
}

void user_mem_observe(const char *name, bool single_page_only) {
    mem_observe.count = 0;
    mem_observe.overflow = false;
    mem_observe.single_page_only = single_page_only;
    mem_observe.active = true;
    i64 status = user_run_disk(name);
    mem_observe.active = false;
    mem_observe.single_page_only = false;
    for (unsigned i = 0; i < mem_observe.count; ++i) {
        const struct mem_observation *v = &mem_observe.events[i].value;
        unsigned pid = mem_observe.events[i].pid;
        if (mem_observe.events[i].exit)
            printk("[memobserve-exit] pid=%u prefetched=%lu useful=%lu wasted=%lu\n",
                   pid, v->prefetched, v->useful, v->wasted);
        else
            printk("[memobserve] tag=%lu pid=%u tick=%lu faults=%lu read_req=%lu read_bytes=%lu "
                   "prefetched=%lu useful=%lu wasted=%lu groups=%lu already_mapped=%lu "
                   "insufficient_slots=%lu block_unavailable=%lu\n", mem_observe.events[i].tag, pid,
                   mem_observe.events[i].tick, v->faults, v->read_req, v->read_bytes,
                   v->prefetched, v->useful, v->wasted, v->groups, v->already_mapped,
                   v->insufficient_slots, v->block_unavailable);
    }
    if (mem_observe.overflow) {
        printk("[memobserve] FAIL: snapshot buffer overflow\n");
        status = -K_ENOSPC;
    }
    printk("[memobserve] result=%ld\n", status);
}

void user_mem_reclaim_check(void) {
    enum { RUNS = 4 };
    reclaim_active = true;
    bool ok = true;
    for (unsigned n = 1; n <= RUNS; ++n) {
        usize before = page_free_count();
        unsigned slots_before = count_backing_owners();
        peak_backing_owners = slots_before;
        i64 result = user_run_disk("memory-full.elf");
        usize after = page_free_count();
        unsigned slots_after = count_backing_owners();
        printk("[memreclaim-run] iteration=%u result=%ld free_before=%lu free_after=%lu slots_before=%u "
               "slots_after=%u faults=%u\n", n, result, before, after, slots_before, slots_after, stats.faults);
        if (result != 37 || before != after || slots_before != 0 || slots_after != 0 ||
            peak_backing_owners == slots_before || !stats.faults) {
            ok = false;
            break;
        }
    }
    reclaim_active = false;
    printk("[memreclaim] %s runs=%u\n", ok ? "PASS" : "FAIL", RUNS);
}

void user_mem_fault_benchmark(const char *name) {
    memset(&mem_profile, 0, sizeof(mem_profile));
    mem_profile.active = true;
    i64 status = user_run_disk(name);
    mem_profile.active = false;
    const struct mem_latency *m = &mem_profile.no_swap, *d = &mem_profile.with_swap;
    printk("[membench-fault] class=no_swap n=%lu min=%lu max=%lu total=%lu\n",
           m->count, m->min, m->max, m->total);
    printk("[membench-fault] class=with_swap n=%lu min=%lu max=%lu total=%lu\n",
           d->count, d->min, d->max, d->total);
    printk("[membench-resident] peak_pages=%u pid=%u limit=%u\n",
           mem_profile.peak_pages, mem_profile.peak_pid, USER_RESIDENT_PAGES);
    bool ok = status == 37 && !mem_profile.failed && d->count &&
              m->count + d->count == stats.faults;
    printk("[membench] %s mode=faults result=%ld faults=%u failed=%u\n",
           ok ? "PASS" : "FAIL", status, stats.faults, mem_profile.failed);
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

void user_sched_benchmark(bool blocking) {
    enum { WORKERS = 4 };
    static struct user_task workers[WORKERS];
    struct sched_sample samples[WORKERS];
    usize before = page_free_count();
    struct image_pages pages;
    unsigned allocated = 0;
    memset(workers, 0, sizeof(workers));
    load_embedded_image(&pages);
    for (; allocated < WORKERS; ++allocated) {
        struct user_task *t = &workers[allocated];
        t->stack = page_alloc();
        if (!t->stack) break;
        t->pid = allocated + 1;
        t->state = PROC_READY;
        t->ctx.regs.x[2] = USER_STACK + PAGE_SIZE;
        t->ctx.regs.x[10] = blocking;
        t->ctx.regs.sepc = USER_TEXT + (uptr)user_sched_worker - (uptr)user_image;
    }
    if (allocated != WORKERS) {
        for (unsigned i = 0; i < allocated; ++i) page_free(workers[i].stack);
        unload_embedded_image(&pages);
        printk("[schedbench] FAIL: could not allocate worker stacks\n");
        return;
    }
    unsigned preemptions = run_tasks_profiled(workers, WORKERS, pages.text, samples);
    unload_embedded_image(&pages);
    KASSERT(page_free_count() == before);
    u64 elapsed = 0;
    for (unsigned i = 0; i < WORKERS; ++i) {
        const struct sched_sample *s = &samples[i];
        if (!s->finished || !s->dispatches || workers[i].status != 37 ||
            s->first_dispatch < s->arrival || s->finish < s->first_dispatch ||
            s->waiting > s->finish - s->arrival) {
            printk("[schedbench] FAIL: worker %u did not complete correctly\n", i + 1);
            return;
        }
        u64 turnaround = s->finish - s->arrival;
        if (turnaround > elapsed) elapsed = turnaround;
    }
    // 输出放在所有进程退出之后，避免串口打印污染计时。
    for (unsigned i = 0; i < WORKERS; ++i) {
        const struct sched_sample *s = &samples[i];
        printk("[schedbench-task] pid=%u turnaround_ticks=%lu waiting_ticks=%lu response_ticks=%lu dispatches=%u\n",
               workers[i].pid, s->finish - s->arrival, s->waiting,
               s->first_dispatch - s->arrival, s->dispatches);
    }
    printk("[schedbench] PASS mode=%s completed=%u window_ticks=%lu preemptions=%u\n",
           blocking ? "blocking" : "cpu", WORKERS, elapsed, preemptions);
}

void select_kernel_table(void) { select_table(root); }
