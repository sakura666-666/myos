.section .text
.globl _start
_start:
    addi sp,sp,-16
    lla a0,path
    li a7,4
    ecall
    bltz a0,fail
    mv s0,a0
    sb zero,0(sp)
    mv a1,sp
    li a2,1
    li a7,5
    ecall
    bltz a0,fail
    mv a0,s0
    li a7,6
    ecall
    lbu s1,0(sp)
    addi s1,s1,1
    sb s1,0(sp)
    lla a0,path
    li a7,4
    ecall
    mv a1,sp
    li a2,1
    li a7,1
    ecall
    li t0,1
    bne a0,t0,fail
    mv a0,s1
    j done
fail:
    li a0,-1
done:
    li a7,2
    ecall
path: .asciz "/counter"
