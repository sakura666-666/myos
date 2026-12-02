/* 执行内核自检；修改分配器或用户态支持后可用监视器 test 驱动检查。 */

#include <debug/selftest.h>
#include <kernel/compiler.h>
#include <lib/panic.h>
#include <console/printk.h>
#include <mm/page.h>
#include <mm/vm.h>
#include <lib/string.h>
/* 混合申请单页和整块，检查对齐、复用和最终空闲页数。 */
static void test_page_blocks(void) {
    usize before = page_free_count();
    const usize pages_per_block = PAGE_BLOCK_SIZE / PAGE_SIZE;
    usize prefix = 0;
    void *prefix_pages[PAGE_BLOCK_SIZE / PAGE_SIZE];
    for (;;) {
        void *page = page_alloc();
        KASSERT(page);
        if ((uptr)page % PAGE_BLOCK_SIZE == 0) {
            page_free(page);
            break;
        }
        KASSERT(prefix < pages_per_block);
        prefix_pages[prefix++] = page;
    }

    u8 *first = page_alloc_block();
    u8 *second = page_alloc_block();
    KASSERT(first && second && first != second);
    KASSERT((uptr)first % PAGE_BLOCK_SIZE == 0 && (uptr)second % PAGE_BLOCK_SIZE == 0);
    for (usize i = 0; i < PAGE_BLOCK_SIZE; ++i) KASSERT(second[i] == 0);
    KASSERT(page_free_count() == before - prefix - 2 * pages_per_block);

    memset(second, 0x5a, PAGE_BLOCK_SIZE);
    page_free_block(second);
    u8 *small = page_alloc();
    KASSERT(small == second);
    page_free_block(first);
    u8 *another = page_alloc();
    KASSERT(another == second + PAGE_SIZE);
    KASSERT(page_alloc_block() == first);
    page_free(small);
    page_free(another);
    u8 *reused = page_alloc_block();
    KASSERT(reused == second);
    for (usize i = 0; i < PAGE_BLOCK_SIZE; ++i) KASSERT(reused[i] == 0);
    page_free_block(reused);
    page_free_block(first);

    for (usize i = 0; i < prefix; ++i) page_free(prefix_pages[i]);
    KASSERT(page_free_count() == before);
}

void selftest_run(void) {
    usize before = page_free_count();
    u8 *a = page_alloc(), *b = page_alloc();
    KASSERT(a && b && a != b);
    KASSERT(!((uptr)a & (PAGE_SIZE - 1)));
    KASSERT(page_free_count() == before - 2);
    for (usize i = 0; i < PAGE_SIZE; ++i) KASSERT(a[i] == 0 && b[i] == 0);
    memset(a, 0x5a, PAGE_SIZE);
    memcpy(b, a, PAGE_SIZE);
    KASSERT(memcmp(a, b, PAGE_SIZE) == 0);
    page_free(a); page_free(b);
    KASSERT(page_free_count() == before);
    u8 *again = page_alloc();
    KASSERT(again);
    for (usize i = 0; i < PAGE_SIZE; ++i) KASSERT(again[i] == 0);
    page_free(again);
    test_page_blocks();
    user_selftest();
    printk("[test] PASS: 64 KiB blocks, packing, reuse\n");
    char overlap[] = "abcde";
    memmove(overlap + 1, overlap, 4);
    KASSERT(memcmp(overlap, "aabcd", 5) == 0);
    KASSERT(strcmp("kernel", "kernel") == 0 && strlen("kernel") == 6);
    printk("[test] PASS: pages, zero-fill, reuse, memory/string helpers\n");
}
