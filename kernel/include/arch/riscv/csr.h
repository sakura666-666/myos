/* 封装 RISC-V 控制状态寄存器的访问及相关位定义。 */

#ifndef EASTOS_RISCV_CSR_H
#define EASTOS_RISCV_CSR_H
#include <kernel/types.h>
#define csr_read(name) ({ u64 value; \
    __asm__ volatile("csrr %0, " #name : "=r"(value)); value; })
#define csr_write(name, value) \
    __asm__ volatile("csrw " #name ", %0" :: "r"((u64)(value)) : "memory")
#define SSTATUS_SIE (1UL << 1)
#define MSTATUS_MPP_MASK (3UL << 11)
#define MSTATUS_MPP_S (1UL << 11)
#define MSTATUS_MIE (1UL << 3)
#define MSTATUS_MPIE (1UL << 7)
static inline u64 arch_irq_save(void) {
    u64 old;
    __asm__ volatile("csrrc %0, sstatus, %1" : "=r"(old)
                     : "r"(SSTATUS_SIE) : "memory");
    return old;
}
static inline void arch_irq_restore(u64 old) {
    if (old & SSTATUS_SIE)
        __asm__ volatile("csrs sstatus, %0" :: "r"(SSTATUS_SIE) : "memory");
}
static inline void arch_wfi(void) { __asm__ volatile("wfi"); }
static inline void arch_breakpoint(void) {
    /* 固定为 4 字节，和当前断点异常处理器的 sepc += 4 保持一致。 */
    __asm__ volatile(".option push\n.option norvc\nebreak\n.option pop");
}
#endif
