#ifndef EASTOS_VM_H
#define EASTOS_VM_H
#include <kernel/types.h>
struct user_task;
void vm_init(void);
#define USER_DATA_BASE 0x40010000UL
#define USER_DATA_PAGES 16
#define SWAP_SECTOR(slot, page) (128UL + ((slot)*USER_DATA_PAGES + (page))*8UL)
int disk_load_elf(const char *name, u8 *page, uptr base, uptr *entry, unsigned slot, usize *data_size);
i64 user_run_disk(const char *name);
i64 user_run_hello(void);
void user_selftest(void);
bool vm_enabled(void);

/* 一次用户程序运行内的换页统计；vmstat 和 [paging] 行共用同一组计数。 */
struct paging_stats {
    u64 faults, page_ins, dirty_outs, swap_reads, swap_writes, evictions;
};
void paging_stats_reset(void);
void paging_stats_print(void);
bool handle_data_fault(struct user_task *task, uptr addr);
#endif
