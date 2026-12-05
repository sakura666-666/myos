/* A repeatable user-space editor for the 1 KiB /draft recovery example. */
.section .text
.globl _start
_start:
    addi sp, sp, -1024
    lla a0, path
    li a7, 4
    ecall
    bltz a0, failed
    mv s0, a0
    mv a1, sp
    li a2, 1024
    li a7, 5
    ecall
    beqz a0, initialize
    li t0, 1024
    bne a0, t0, failed
    lbu t0, 17(sp)
    beqz t0, first_edit
    lbu t0, 513(sp)
    beqz t0, disjoint_edit
    li t0, 2
    sb t0, 770(sp)
    li s1, 4
    j save
initialize:
    mv t0, sp
    li t1, 1024
zero_loop:
    sb zero, 0(t0)
    addi t0, t0, 1
    addi t1, t1, -1
    bnez t1, zero_loop
    li t0, 90
    sb t0, 1023(sp)
    li s1, 1
    j save
first_edit:
    li t0, 1
    sb t0, 17(sp)
    sb t0, 770(sp)
    li s1, 2
    j save
disjoint_edit:
    li t0, 1
    sb t0, 513(sp)
    li s1, 3
save:
    mv a0, s0
    li a7, 6
    ecall
    bltz a0, failed
    lla a0, path
    li a7, 4
    ecall
    bltz a0, failed
    mv a1, sp
    li a2, 1024
    li a7, 1
    ecall
    li t0, 1024
    bne a0, t0, failed
    mv a0, s1
    j done
failed:
    li a0, 99
done:
    li a7, 2
    ecall
path: .asciz "/draft"
