#include <kernel/panic.h>
#include <kernel/printk.h>
#include <arch/riscv/csr.h>
NORETURN void panic(const char *reason) {
    (void)arch_irq_save();
    printk("\n[PANIC] %s\nCPU stopped. Use GDB to inspect.\n", reason);
    for (;;) arch_wfi();
}
