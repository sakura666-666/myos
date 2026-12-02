/* 封装编译器相关宏，供底层代码表达编译属性。 */

#ifndef EASTOS_COMPILER_H
#define EASTOS_COMPILER_H
#define NORETURN __attribute__((noreturn))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ALIGN_UP(n, a) (((n) + (a) - 1) & ~((a) - 1))
#define UNUSED(x) ((void)(x))
#endif
