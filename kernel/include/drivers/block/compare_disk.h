#pragma once
#include <kernel/types.h>
#define CMP_DISK_SECTORS 131072UL
#define CMP_DISK_FIRST 65536UL
#define CMP_DISK_COUNT (CMP_DISK_SECTORS - CMP_DISK_FIRST)
int compare_disk_capacity(u64 *out);
void compare_disk_benchmark(const char *mode);
