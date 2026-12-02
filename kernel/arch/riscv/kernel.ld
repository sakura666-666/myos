/* 内核链接脚本，规定入口和各段在内存中的排列。 */

OUTPUT_ARCH(riscv)
ENTRY(_entry)
MEMORY { RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 128M }
PHDRS { text PT_LOAD FLAGS(5); rodata PT_LOAD FLAGS(4); data PT_LOAD FLAGS(6); }
SECTIONS {
    . = ORIGIN(RAM);
    __kernel_start = .;
    .text : ALIGN(4096) { KEEP(*(.text.boot)) *(.text .text.*) } >RAM :text
    .rodata : ALIGN(4096) { *(.rodata .rodata.* .srodata .srodata.*) } >RAM :rodata
    .data : ALIGN(4096) {
        __global_pointer$ = . + 0x800;
        *(.data .data.* .sdata .sdata.*)
    } >RAM :data
    __ro_start = ADDR(.rodata);
    __rw_start = ALIGN(ADDR(.rodata) + SIZEOF(.rodata), 4096);
    .bss (NOLOAD) : ALIGN(4096) {
        __bss_start = .;
        *(.bss .bss.* .sbss .sbss.*) *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } >RAM :data
    . = ALIGN(4096);
    __kernel_end = .;
    ASSERT(__kernel_end < ORIGIN(RAM) + LENGTH(RAM), "kernel exceeds RAM")
    /DISCARD/ : { *(.eh_frame .eh_frame.* .comment) }
}
