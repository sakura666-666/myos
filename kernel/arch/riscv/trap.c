/* 解释陷入原因，处理或分派中断和同步异常。 */

#include <arch/riscv/trap.h>
#include <arch/riscv/csr.h>
#include <lib/panic.h>
#include <console/printk.h>
void trap_init(void) {
    csr_write(stvec, (uptr)trap_entry);
    csr_write(sie, 0); /* 定时器/外部中断尚未实现，不能提前开启。 */
}
/* 根据异常原因决定是否能恢复执行，返回地址由异常类型决定。 */
void trap_dispatch(struct trap_frame *frame) {
    if (frame->scause == 3) {
        printk("[trap] breakpoint recovered, sepc=%p\n", (void *)frame->sepc);
        frame->sepc += 4; /* 仅恢复 arch_breakpoint 发出的非压缩 ebreak。 */
        return;
    }
    printk("[trap] scause=%lx sepc=%p stval=%p\n", frame->scause,
           (void *)frame->sepc, (void *)frame->stval);
    panic("unhandled trap");
}
