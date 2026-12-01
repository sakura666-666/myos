#ifndef EASTOS_VM_H
#define EASTOS_VM_H
#include <kernel/types.h>
void vm_init(void);
void user_selftest(void);
bool vm_enabled(void);
#endif
