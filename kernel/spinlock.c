#include <kernel/spinlock.h>
#include <arch/riscv/csr.h>
u64 spin_lock_irqsave(struct spinlock *lock) {
    u64 flags = arch_irq_save();
    while (__atomic_exchange_n(&lock->locked, 1, __ATOMIC_ACQUIRE)) { }
    return flags;
}
void spin_unlock_irqrestore(struct spinlock *lock, u64 flags) {
    __atomic_store_n(&lock->locked, 0, __ATOMIC_RELEASE);
    arch_irq_restore(flags);
}
