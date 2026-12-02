/* 定义内核共用的基础数据类型。 */

#ifndef EASTOS_TYPES_H
#define EASTOS_TYPES_H
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef signed long i64;
typedef unsigned long usize;
typedef unsigned long uptr;
typedef _Bool bool;
#define true 1
#define false 0
#define NULL ((void *)0)
_Static_assert(sizeof(uptr) == 8, "EastOS requires RV64");
#endif
