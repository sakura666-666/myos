#include <syscall/syscall.h>
#include <kernel/compiler.h>
#include <kernel/error.h>
i64 syscall_dispatch(u64 number, const u64 args[6]) {
    UNUSED(number); UNUSED(args); return -K_ENOSYS;
}
