/* 定义启动信息结构，与 boot/info.c 中的实例配套。 */

#ifndef EASTOS_BOOT_INFO_H
#define EASTOS_BOOT_INFO_H
#include <kernel/types.h>
struct boot_info { u64 hart_id; uptr dtb_address; };
extern struct boot_info boot_info;
#endif
