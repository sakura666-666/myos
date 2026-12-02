/* 处理无法继续执行的内核错误，输出诊断信息。 */

#include <lib/panic.h>
#include <console/printk.h>
#include <arch/riscv/csr.h>
NORETURN void panic(const char *reason) {
    (void)arch_irq_save();
    printk("\n[PANIC] %s\nCPU stopped. Use GDB to inspect.\n", reason);
    for (;;) arch_wfi();
}
