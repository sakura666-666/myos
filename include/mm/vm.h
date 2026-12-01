#ifndef EASTOS_VM_H
#define EASTOS_VM_H
#include <kernel/types.h>
void vm_init(void);
int disk_load_elf(const char *name, u8 *page, uptr base, uptr *entry);
i64 user_run_disk(const char *name);
i64 user_run_hello(void);
void user_selftest(void);
bool vm_enabled(void);
#endif
