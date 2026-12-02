/* 声明格式化内核输出接口。 */

#ifndef EASTOS_PRINTK_H
#define EASTOS_PRINTK_H
/* 支持 %s %c %d %u %x %p %%、%ld %lu %lx；不支持浮点/宽度。 */
void printk(const char *fmt, ...);
#endif
