/* 声明虚拟内存和地址空间接口，供内核其他模块使用。 */

#ifndef EASTOS_VM_H
#define EASTOS_VM_H
#include <kernel/types.h>
void vm_init(void);
#define USER_DATA_BASE 0x40010000UL
#define USER_DATA_PAGES 256
#define SWAP_SECTOR(slot, page) (128UL + ((slot)*USER_DATA_PAGES + (page))*8UL)
int disk_load_elf(const char *name, u8 *page, uptr base, uptr *entry, unsigned slot, usize *data_size);
i64 user_run_disk(const char *name);
i64 user_run_hello(void);
void user_selftest(void);
void user_sched_benchmark(bool blocking);
bool vm_enabled(void);
#endif
