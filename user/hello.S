.section .rodata.user,"a",@progbits
.option push
.option norelax
.option norvc
.balign 4
.globl user_image, user_image_end, user_ro_test
user_image:
    li a0, 1
    lla a1, .Lmessage
    li a2, 13
    li a7, 1  /* EastOS SYS_WRITE */
    ecall
    addi a0, a0, -13
    li a7, 2  /* EastOS SYS_EXIT */
    ecall
    unimp
user_ro_test:
    sb zero, 0(a0)
    unimp
.Lmessage:
    .ascii "hello EastOS\n"
.balign 4
.globl user_worker
user_worker:
    /* The private stack retains the task ID across arbitrary preemptions. */
    addi sp, sp, -16
    sd a0, 0(sp)
    rdtime t0
    li t1, 500000
    add t0, t0, t1
1:  rdtime t1
    bltu t1, t0, 1b
    li a7, 3
    ecall
    li a7, 7          /* getpid */
    ecall
    ld t0, 0(sp)
    bne a0, t0, .Lfailed
    li t0, 1
    bne a0, t0, .Ldone
    lla a0, .Lpath
    li a7, 4          /* open or create */
    ecall
    mv s0, a0
    mv a1, sp
    li a2, 8
    li a7, 1
    ecall
    li t0, 8
    bne a0, t0, .Lfailed
    mv a0, s0
    li a7, 6          /* close */
    ecall
    bnez a0, .Lfailed
    lla a0, .Lpath
    li a7, 4
    ecall
    mv s0, a0
    addi a1, sp, 8
    li a2, 8
    li a7, 5          /* read */
    ecall
    li t0, 8
    bne a0, t0, .Lfailed
    ld t0, 8(sp)
    li t1, 1
    bne t0, t1, .Lfailed
    mv a0, s0
    li a7, 6
    ecall
    bnez a0, .Lfailed
.Ldone:
    ld a0, 0(sp)
    li a7, 2
    ecall
    unimp
.Lfailed:
    li a0, -1
    li a7, 2
    ecall
.Lpath: .asciz "/worker"
.balign 4
.globl user_sched_worker
user_sched_worker:
    /* Fixed work, not a wall-clock busy wait: time off CPU cannot complete a loop. */
    mv s0, a0
    li s1, 3
.Lsched_round:
    li t0, 1000000
.Lsched_spin:
    addi t0, t0, -1
    bnez t0, .Lsched_spin
    beqz s0, .Lsched_yield
    li a0, 20
    li a7, 10 /* SYS_SLEEP, milliseconds */
    ecall
.Lsched_yield:
    li a7, 3 /* SYS_YIELD */
    ecall
    addi s1, s1, -1
    bnez s1, .Lsched_round
    li a0, 37
    li a7, 2 /* SYS_EXIT */
    ecall
    unimp
user_image_end:
.option pop
