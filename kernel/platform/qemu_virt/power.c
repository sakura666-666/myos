/* 操作 QEMU virt 平台的电源设备，完成关机等平台操作。 */

#include <platform/power.h>
#include <platform/qemu_virt.h>
#include <arch/riscv/csr.h>
NORETURN void platform_shutdown(void) {
    *(volatile u32 *)PLATFORM_TEST_BASE = 0x5555;
    for (;;) arch_wfi();
}
