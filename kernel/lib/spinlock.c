/* 实现自旋锁，为内核共享状态提供互斥访问。 */

#include <lib/spinlock.h>
#include <arch/riscv/csr.h>
/* 保留调用前的中断状态，以免同一处理器在临界区内被中断后再次争用锁。 */
u64 spin_lock_irqsave(struct spinlock *lock) {
    u64 flags = arch_irq_save();
    while (__atomic_exchange_n(&lock->locked, 1, __ATOMIC_ACQUIRE)) { }
    return flags;
}
/* 先发布临界区内的更新并释放锁，再恢复调用者先前的中断状态。 */
void spin_unlock_irqrestore(struct spinlock *lock, u64 flags) {
    __atomic_store_n(&lock->locked, 0, __ATOMIC_RELEASE);
    arch_irq_restore(flags);
}
