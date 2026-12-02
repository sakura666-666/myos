/* 声明自旋锁类型及加锁解锁接口。 */

#ifndef EASTOS_SPINLOCK_H
#define EASTOS_SPINLOCK_H
#include <kernel/types.h>
struct spinlock { u32 locked; };
#define SPINLOCK_INIT { 0 }
u64 spin_lock_irqsave(struct spinlock *lock);
void spin_unlock_irqrestore(struct spinlock *lock, u64 flags);
#endif
