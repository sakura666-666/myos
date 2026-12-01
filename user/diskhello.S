.section .text
.globl _start
_start:
    li a0, 5
    li a7, 10  /* sleep for 5 ms */
    ecall
    li a0, 1
    lla a1, message
    li a2, 15
    li a7, 1
    ecall
    addi a0, a0, -8  /* successful write returns 15, exit with 7 */
    li a7, 2
    ecall
    unimp
message: .ascii "hello from ELF\n"
