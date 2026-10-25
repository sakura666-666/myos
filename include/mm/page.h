#ifndef EASTOS_PAGE_H
#define EASTOS_PAGE_H
#include <kernel/types.h>
#define PAGE_SIZE 4096UL
void page_init(void);
void *page_alloc(void); /* 失败返回 NULL；成功返回清零的物理页。 */
void page_free(void *page); /* 非法地址/重复释放会 panic。 */
usize page_free_count(void);
uptr page_managed_begin(void);
#endif
