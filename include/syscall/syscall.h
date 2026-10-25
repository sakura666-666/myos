#ifndef EASTOS_SYSCALL_H
#define EASTOS_SYSCALL_H
#include <kernel/types.h>
/* 项目自己的编号；当前未接入用户态 trap。 */
enum syscall_number { SYS_WRITE = 1, SYS_EXIT = 2, SYS_YIELD = 3 };
i64 syscall_dispatch(u64 number, const u64 args[6]);
#endif
