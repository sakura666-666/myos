/* kernel_main 汇集各子系统初始化，启动后进入内核监视器。 */

#include <kernel/main.h>
#include <kernel/config.h>
#include <console/console.h>
#include <console/printk.h>
#include <console/monitor.h>
#include <debug/selftest.h>
#include <arch/riscv/trap.h>
#include <mm/page.h>
#include <mm/vm.h>
NORETURN void kernel_main(void) {
    console_init();
    printk("\n=== " KERNEL_NAME " " KERNEL_VERSION " ===\n");
    trap_init();
    printk("[boot] S-mode trap entry installed; interrupts OFF\n");
    page_init();
    vm_init();
    printk("[vm] Sv39 alias test passed\n");
    printk("[mm] physical allocator ready, free pages=%lu\n", page_free_count());
    selftest_run();
    /* 后续模块完成并通过测试后，在这里按依赖顺序接入。 */
    monitor_run();
}
