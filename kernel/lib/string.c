/* 实现独立内核环境中的内存复制、清零和字符串操作。 */

#include <lib/string.h>
void *memset(void *dst, int c, usize n) {
    u8 *p = dst; while (n--) *p++ = (u8)c; return dst;
}
void *memcpy(void *dst, const void *src, usize n) {
    u8 *d = dst; const u8 *s = src; while (n--) *d++ = *s++; return dst;
}
/* 源和目的可能重叠；复制方向决定尚未读取的字节会不会被覆盖。 */
void *memmove(void *dst, const void *src, usize n) {
    u8 *d = dst; const u8 *s = src;
    if ((uptr)d < (uptr)s) while (n--) *d++ = *s++;
    else { d += n; s += n; while (n--) *--d = *--s; }
    return dst;
}
int memcmp(const void *a, const void *b, usize n) {
    const u8 *x = a, *y = b;
    while (n--) { if (*x != *y) return (int)*x - (int)*y; ++x; ++y; }
    return 0;
}
usize strlen(const char *s) { usize n = 0; while (s[n]) ++n; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(u8)*a - (int)(u8)*b;
}
