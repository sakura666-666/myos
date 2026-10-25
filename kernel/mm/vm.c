#include <mm/vm.h>
#include <kernel/compiler.h>
#include <kernel/error.h>
int vm_init(void) { return -K_ENOSYS; }
int vm_map(uptr va, uptr pa, usize size, u64 flags) {
    UNUSED(va); UNUSED(pa); UNUSED(size); UNUSED(flags);
    return -K_ENOSYS;
}
