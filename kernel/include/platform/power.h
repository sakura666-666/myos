/* 声明平台电源控制接口，供监视器关机等路径使用。 */

#ifndef EASTOS_POWER_H
#define EASTOS_POWER_H
#include <kernel/compiler.h>
NORETURN void platform_shutdown(void);
#endif
