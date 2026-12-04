#ifndef EASTOS_LOADER_OBSERVE_H
#define EASTOS_LOADER_OBSERVE_H
#include <kernel/types.h>

struct loader_counts {
    u64 lookups, cache_hits, archive_headers, elf_sectors, loaded;
};

void loader_observe(struct loader_counts *counts);
#endif
