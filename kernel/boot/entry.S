/* CPU 进入内核的汇编入口，准备启动所需环境并移交 C 代码。 */

#include <kernel/config.h>
.section .text.boot, "ax"
.globl _entry
.align 2
/* 刚上电还没有可用的 C 调用栈。先准备栈，再进入早期 C 启动代码。 */
_entry:
    /* QEMU 给 a0=hart ID，a1=DTB；只允许 hart 0 进入当前骨架。 */
    csrw mie, zero
    csrw satp, zero
    bnez a0, .Lpark
    /* 在设置栈/调用 C 函数之前清零 BSS。保留 a0/a1。 */
    la t0, __bss_start
    la t1, __bss_end
.Lclear:
    bgeu t0, t1, .Lstack
    sd zero, 0(t0)
    addi t0, t0, 8
    j .Lclear
.Lstack:
    la sp, boot_stack_top
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    call boot_start
.Lpark:
    wfi
    j .Lpark

.section .bss.stack, "aw", @nobits
.balign 16
boot_stack:
    .space BOOT_STACK_SIZE
.globl boot_stack_top
boot_stack_top:
