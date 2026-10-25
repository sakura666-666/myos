#ifndef EASTOS_VM_H
#define EASTOS_VM_H
#include <kernel/types.h>
/* TODO：Sv39 页表、权限和 TLB 刷新；当前 S-mode 使用物理地址。 */
int vm_init(void);
int vm_map(uptr va, uptr pa, usize size, u64 flags);
#endif
