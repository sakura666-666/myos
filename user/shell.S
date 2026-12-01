.section .text
.globl _start
_start:
    addi sp,sp,-128
prompt:
    lla a1,prompt_text
    li a2,4
    jal ra,print
    li s0,0
read_key:
    li a7,11
    ecall
    li t0,13
    beq a0,t0,execute
    li t0,10
    beq a0,t0,execute
    li t0,127
    beq a0,t0,erase
    li t0,8
    beq a0,t0,erase
    li t0,32
    bltu a0,t0,read_key
    li t0,99
    bgeu s0,t0,read_key
    add a1,sp,s0
    sb a0,0(a1)
    addi s0,s0,1
    li a2,1
    jal ra,print
    j read_key
erase:
    beqz s0,read_key
    addi s0,s0,-1
    lla a1,erase_text
    li a2,3
    jal ra,print
    j read_key
execute:
    add t0,sp,s0
    sb zero,0(t0)
    lla a1,newline
    li a2,1
    jal ra,print
    beqz s0,prompt
    li t0,2
    bne s0,t0,check_cat
    lhu t0,0(sp)
    li t1,0x736c
    bne t0,t1,launch
    li a7,12
    ecall
    j prompt
check_cat:
    lw t0,0(sp)
    li t1,0x20746163
    bne t0,t1,check_exit
    addi a0,sp,4
    li a7,13
    ecall
    bltz a0,failed
    mv s1,a0
cat_loop:
    mv a0,s1
    mv a1,sp
    li a2,100
    li a7,5
    ecall
    blez a0,cat_done
    mv a2,a0
    mv a1,sp
    jal ra,print
    j cat_loop
cat_done:
    mv a0,s1
    li a7,6
    ecall
    j prompt
check_exit:
    li t0,4
    bne s0,t0,launch
    lw t0,0(sp)
    li t1,0x74697865
    beq t0,t1,quit
launch:
    mv a0,sp
    li a7,8
    ecall
    bltz a0,failed
    li a7,9
    ecall
    j prompt
failed:
    lla a1,error_text
    li a2,14
    jal ra,print
    j prompt
quit:
    li a0,0
    li a7,2
    ecall
print:
    li a0,1
    li a7,1
    ecall
    ret
prompt_text: .ascii "sh> "
newline: .byte 10
erase_text: .ascii "\b \b"
error_text: .ascii "launch failed\n"
