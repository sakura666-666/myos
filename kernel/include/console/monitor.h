/* 声明内核监视器接口，供启动代码进入交互循环。 */

#ifndef EASTOS_MONITOR_H
#define EASTOS_MONITOR_H
#include <kernel/compiler.h>
NORETURN void monitor_run(void);
#endif
