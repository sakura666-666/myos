/* 声明物理页和连续块分配接口，调用者由此申请或释放内存。 */

#ifndef EASTOS_PAGE_H
#define EASTOS_PAGE_H
#include <kernel/types.h>
#define PAGE_SIZE 4096UL
#define PAGE_BLOCK_SIZE (64UL * 1024)
void page_init(void);
void *page_alloc(void); /* 失败返回 NULL；成功返回清零的物理页。 */
void page_free(void *page); /* 非法地址/重复释放会 panic。 */
/* 申请 64 KiB 对齐的连续物理块，成功时清零，失败返回 NULL。 */
void *page_alloc_block(void);
/* 将仍在使用的整块拆为 16 个已分配的单页，之后可逐页释放。 */
void page_split_block(void *base);
/* 必须传入尚未释放的整块起始地址，错误用法会 panic。 */
void page_free_block(void *base);
/* 剩余内存以 4 KiB 为单位计数。 */
usize page_free_count(void);
uptr page_managed_begin(void);
#endif
