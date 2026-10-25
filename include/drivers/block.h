#ifndef EASTOS_BLOCK_H
#define EASTOS_BLOCK_H
#include <kernel/types.h>
/* TODO：virtio-blk 驱动，sector 单位为 512 字节。 */
int block_read(u64 sector, void *buffer);
int block_write(u64 sector, const void *buffer);
#endif
