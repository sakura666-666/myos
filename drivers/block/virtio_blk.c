#include <drivers/block.h>
#include <kernel/compiler.h>
#include <kernel/error.h>
int block_read(u64 sector, void *buffer) {
    UNUSED(sector); UNUSED(buffer); return -K_ENOSYS;
}
int block_write(u64 sector, const void *buffer) {
    UNUSED(sector); UNUSED(buffer); return -K_ENOSYS;
}
