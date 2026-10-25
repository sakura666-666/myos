#include <kernel/selftest.h>
#include <kernel/panic.h>
#include <kernel/printk.h>
#include <mm/page.h>
#include <lib/string.h>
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
    char overlap[] = "abcde";
    memmove(overlap + 1, overlap, 4);
    KASSERT(memcmp(overlap, "aabcd", 5) == 0);
    KASSERT(strcmp("kernel", "kernel") == 0 && strlen("kernel") == 6);
    printk("[test] PASS: pages, zero-fill, reuse, memory/string helpers\n");
}
