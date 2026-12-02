/* 声明致命错误处理和断言接口。 */

#ifndef EASTOS_PANIC_H
#define EASTOS_PANIC_H
#include <kernel/compiler.h>
NORETURN void panic(const char *reason);
#define KASSERT(c) do { if (!(c)) panic("assertion failed: " #c); } while (0)
#endif
