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
#include "../tests/guest/workers.inc"
user_image_end:
.option pop
