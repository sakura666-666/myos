#ifndef EASTOS_CONFIG_H
#define EASTOS_CONFIG_H
#define KERNEL_NAME "EastOS"
#define KERNEL_VERSION "0.1.0-skeleton"
#define BOOT_STACK_SIZE 16384
#define MONITOR_LINE_MAX 128

/* 每进程可换页数据段的常驻页框数。默认 3 页保留“小预算强制换页”的演示语义，
 * make RESIDENT=N 可覆盖，用于和更大预算做同口径对比。 */
#ifndef USER_RESIDENT_PAGES
#define USER_RESIDENT_PAGES 3
#endif
#endif
