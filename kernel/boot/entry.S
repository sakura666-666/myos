/* CPU 进入内核的汇编入口，准备启动所需环境并移交 C 代码。 */

#include <kernel/config.h>
.section .text.boot, "ax"
.globl _entry
.align 2
/* 刚上电还没有可用的 C 调用栈。先准备栈，再进入早期 C 启动代码。 */
_entry:
    /* QEMU 给 a0=hart ID，a1=DTB；hart 0 清零 BSS，hart 1 在独立栈上启动。 */
    csrw mie, zero
    csrw satp, zero
    beqz a0, .Lprimary
    li t0, 1
    bne a0, t0, .Lpark
    la t0, boot_gate
.Lwait:
    lw t1, 0(t0)
    beqz t1, .Lwait
    fence r,rw
    la sp, secondary_stack_top
    j .Lgp
.Lprimary:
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
    la t0, boot_gate
    li t1, 1
    fence rw,w
    sw t1, 0(t0)
.Lgp:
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
    .space BOOT_STACK_SIZE
secondary_stack_top:
.section .data
.balign 4
boot_gate: .word 0
