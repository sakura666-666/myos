#include <mm/page.h>
#include <kernel/compiler.h>
#include <kernel/panic.h>
#include <kernel/spinlock.h>
#include <platform/qemu_virt.h>
#include <lib/string.h>
extern char __kernel_end[];
struct free_page { struct free_page *next; };
static struct free_page *head;
static struct spinlock lock = SPINLOCK_INIT;
static usize free_pages;
static uptr managed_begin;
/* 0=不可分配，1=空闲，2=已分配；用来检查重复释放。 */
static u8 state[PLATFORM_RAM_SIZE / PAGE_SIZE];
static usize index_of(uptr p) { return (p - PLATFORM_RAM_BASE) / PAGE_SIZE; }
void page_init(void) {
    managed_begin = ALIGN_UP((uptr)__kernel_end, PAGE_SIZE);
    KASSERT(managed_begin >= PLATFORM_RAM_BASE && managed_begin < PLATFORM_RAM_END);
    head = NULL; free_pages = 0;
    for (uptr p = managed_begin; p < PLATFORM_RAM_END; p += PAGE_SIZE) {
        struct free_page *node = (void *)p;
        node->next = head; head = node; state[index_of(p)] = 1; ++free_pages;
    }
}
void *page_alloc(void) {
    u64 flags = spin_lock_irqsave(&lock);
    struct free_page *node = head;
    if (node) {
        head = node->next; state[index_of((uptr)node)] = 2; --free_pages;
    }
    spin_unlock_irqrestore(&lock, flags);
    if (node) memset(node, 0, PAGE_SIZE);
    return node;
}
void page_free(void *page) {
    uptr p = (uptr)page;
    KASSERT(!(p & (PAGE_SIZE - 1)) && p >= managed_begin && p < PLATFORM_RAM_END);
    u64 flags = spin_lock_irqsave(&lock);
    KASSERT(state[index_of(p)] == 2);
    memset(page, 0xa5, PAGE_SIZE);
    struct free_page *node = page;
    node->next = head; head = node; state[index_of(p)] = 1; ++free_pages;
    spin_unlock_irqrestore(&lock, flags);
}
usize page_free_count(void) {
    u64 flags = spin_lock_irqsave(&lock);
    usize count = free_pages;
    spin_unlock_irqrestore(&lock, flags);
    return count;
}
uptr page_managed_begin(void) { return managed_begin; }
