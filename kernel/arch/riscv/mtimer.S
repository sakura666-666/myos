/* 机器态定时器入口，支持产生调度所用的时钟事件。 */

/* QEMU virt, per-hart timer and mailbox. Forward MTIP/MSIP to delegated supervisor software IRQ. */
.section .text
.balign 4
.globl mtimer_init
mtimer_init:
    la t0, timer_scratch
    csrr t1, mhartid
    slli t1, t1, 5
    add t0, t0, t1
    csrw mscratch, t0
    la t0, machine_timer_vector
    csrw mtvec, t0
    li t0, 0x0200bff8
    ld t1, 0(t0)
    li t2, 100000 /* 10 ms at the virt machine timebase of 10 MHz */
    add t1, t1, t2
    li t0, 0x02004000
    csrr t2, mhartid
    slli t2, t2, 3
    add t0, t0, t2
    sd t1, 0(t0)
    li t0, 136
    csrs mie, t0
    ret
.balign 4
/* 处理机器态定时器事件并通知主管态，使调度器得到时钟事件。 */
machine_timer_vector:
    csrrw t0, mscratch, t0
    sd t1, 0(t0)
    sd t2, 8(t0)
    csrr t1, mcause
    li t2, 0x8000000000000003
    beq t1, t2, .Lipi
    li t2, 0x8000000000000007
    bne t1, t2, .Lfatal
    li t1, 0x0200bff8
    ld t2, 0(t1)
    li t1, 100000
    add t2, t2, t1
    li t1, 0x02004000
    sd t2, 16(t0)
    csrr t2, mhartid
    slli t2, t2, 3
    add t1, t1, t2
    ld t2, 16(t0)
    sd t2, 0(t1)
    j .Lsignal
.Lipi:
    csrr t1, mhartid
    slli t1, t1, 2
    li t2, 0x02000000
    add t1, t1, t2
    sw zero, 0(t1)
.Lsignal:
    csrsi mip, 2
    ld t2, 8(t0)
    ld t1, 0(t0)
    csrrw t0, mscratch, t0
    mret
.Lfatal:
    wfi
    j .Lfatal
.section .bss
.balign 16
timer_scratch: .space 64
