/* 声明内核主入口，连接早期引导与内核初始化。 */

#ifndef EASTOS_MAIN_H
#define EASTOS_MAIN_H
#include <kernel/compiler.h>
NORETURN void kernel_main(void);
#endif
