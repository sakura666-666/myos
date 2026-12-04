#pragma once
#include <kernel/types.h>
#define DISKBENCH_CAPACITY 131072UL
#define DISKBENCH_FIRST 65536UL
#define DISKBENCH_COUNT (DISKBENCH_CAPACITY - DISKBENCH_FIRST)
int diskbench_open_scratch(void);
int diskbench_scratch_io(u64 sector, void *buf, unsigned bytes, bool write);
void diskbench_close_scratch(void);
void disk_benchmark(const char *mode);
