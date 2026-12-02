/* 声明内核可用的字符串及内存操作。 */

#ifndef EASTOS_STRING_H
#define EASTOS_STRING_H
#include <kernel/types.h>
void *memset(void *dst, int c, usize n);
void *memcpy(void *dst, const void *src, usize n);
void *memmove(void *dst, const void *src, usize n);
int memcmp(const void *a, const void *b, usize n);
usize strlen(const char *s);
int strcmp(const char *a, const char *b);
#endif
