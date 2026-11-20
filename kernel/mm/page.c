#include <mm/page.h>
#include <kernel/compiler.h>
#include <kernel/panic.h>
#include <kernel/spinlock.h>
#include <platform/qemu_virt.h>
#include <lib/string.h>

#define PAGES_PER_BLOCK (PAGE_BLOCK_SIZE / PAGE_SIZE)
#define BLOCK_COUNT (PLATFORM_RAM_SIZE / PAGE_BLOCK_SIZE)
#define BITMAP_WORD_BITS 64UL
#define BITMAP_WORDS ((BLOCK_COUNT + BITMAP_WORD_BITS - 1) / BITMAP_WORD_BITS)
#define ALL_PAGES_FREE ((u16)0xffff)

_Static_assert(PAGES_PER_BLOCK == 16, "each block must contain 16 pages");
_Static_assert(PLATFORM_RAM_BASE % PAGE_BLOCK_SIZE == 0, "RAM base must be block-aligned");
_Static_assert(PLATFORM_RAM_SIZE % PAGE_BLOCK_SIZE == 0, "RAM must contain whole blocks");

struct page_block {
    u16 free_mask;
    bool whole_allocated;
};

extern char __kernel_end[];
static struct page_block blocks[BLOCK_COUNT];
static u64 full_free[BITMAP_WORDS];
static u64 partial_free[BITMAP_WORDS];
static struct spinlock lock = SPINLOCK_INIT;
static usize free_pages;
static uptr managed_begin;

/* 两张摘要位图分别索引完全空闲和部分空闲的块。 */
static void update_summary(usize index) {
    usize word = index / BITMAP_WORD_BITS;
    u64 bit = 1UL << (index % BITMAP_WORD_BITS);
    u16 mask = blocks[index].free_mask;
    full_free[word] &= ~bit;
    partial_free[word] &= ~bit;
    if (mask == ALL_PAGES_FREE) {
        full_free[word] |= bit;
    } else if (mask != 0) {
        partial_free[word] |= bit;
    }
}

static usize first_set(u64 bits) {
    usize bit = 0;
    while (!(bits & 1UL)) {
        ++bit;
        bits >>= 1;
    }
    return bit;
}

static usize first_block(const u64 *bitmap) {
    for (usize word = 0; word < BITMAP_WORDS; ++word) {
        if (bitmap[word]) return word * BITMAP_WORD_BITS + first_set(bitmap[word]);
    }
    return BLOCK_COUNT;
}

void page_init(void) {
    managed_begin = ALIGN_UP((uptr)__kernel_end, PAGE_SIZE);
    KASSERT(managed_begin >= PLATFORM_RAM_BASE && managed_begin < PLATFORM_RAM_END);
    free_pages = (PLATFORM_RAM_END - managed_begin) / PAGE_SIZE;
    usize first = (managed_begin - PLATFORM_RAM_BASE) / PAGE_BLOCK_SIZE;
    usize reserved_pages = ((managed_begin - PLATFORM_RAM_BASE) % PAGE_BLOCK_SIZE) / PAGE_SIZE;
    for (usize index = first; index < BLOCK_COUNT; ++index) {
        blocks[index].free_mask = index == first
            ? (u16)(ALL_PAGES_FREE << reserved_pages) : ALL_PAGES_FREE;
        update_summary(index);
    }
}

void *page_alloc(void) {
    u64 flags = spin_lock_irqsave(&lock);
    usize index = first_block(partial_free);
    if (index == BLOCK_COUNT) index = first_block(full_free);
    void *page = NULL;
    if (index != BLOCK_COUNT) {
        usize slot = first_set(blocks[index].free_mask);
        blocks[index].free_mask &= (u16)~(1UL << slot);
        update_summary(index);
        --free_pages;
        page = (void *)(PLATFORM_RAM_BASE + index * PAGE_BLOCK_SIZE + slot * PAGE_SIZE);
    }
    spin_unlock_irqrestore(&lock, flags);
    if (page) memset(page, 0, PAGE_SIZE);
    return page;
}

void *page_alloc_block(void) {
    u64 flags = spin_lock_irqsave(&lock);
    usize index = first_block(full_free);
    void *base = NULL;
    if (index != BLOCK_COUNT) {
        blocks[index].free_mask = 0;
        blocks[index].whole_allocated = true;
        update_summary(index);
        free_pages -= PAGES_PER_BLOCK;
        base = (void *)(PLATFORM_RAM_BASE + index * PAGE_BLOCK_SIZE);
    }
    spin_unlock_irqrestore(&lock, flags);
    if (base) memset(base, 0, PAGE_BLOCK_SIZE);
    return base;
}

void page_free(void *page) {
    uptr addr = (uptr)page;
    KASSERT(addr % PAGE_SIZE == 0 && addr >= managed_begin && addr < PLATFORM_RAM_END);
    usize offset = addr - PLATFORM_RAM_BASE;
    usize index = offset / PAGE_BLOCK_SIZE;
    u16 bit = (u16)(1UL << ((offset % PAGE_BLOCK_SIZE) / PAGE_SIZE));
    u64 flags = spin_lock_irqsave(&lock);
    KASSERT(!blocks[index].whole_allocated && !(blocks[index].free_mask & bit));
    memset(page, 0xa5, PAGE_SIZE);
    blocks[index].free_mask |= bit;
    update_summary(index);
    ++free_pages;
    spin_unlock_irqrestore(&lock, flags);
}

void page_free_block(void *base) {
    uptr addr = (uptr)base;
    KASSERT(addr % PAGE_BLOCK_SIZE == 0 && addr >= managed_begin && addr < PLATFORM_RAM_END);
    usize index = (addr - PLATFORM_RAM_BASE) / PAGE_BLOCK_SIZE;
    u64 flags = spin_lock_irqsave(&lock);
    KASSERT(blocks[index].whole_allocated);
    memset(base, 0xa5, PAGE_BLOCK_SIZE);
    blocks[index].whole_allocated = false;
    blocks[index].free_mask = ALL_PAGES_FREE;
    update_summary(index);
    free_pages += PAGES_PER_BLOCK;
    spin_unlock_irqrestore(&lock, flags);
}

usize page_free_count(void) {
    u64 flags = spin_lock_irqsave(&lock);
    usize count = free_pages;
    spin_unlock_irqrestore(&lock, flags);
    return count;
}

uptr page_managed_begin(void) {
    return managed_begin;
}
