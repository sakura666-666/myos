OUTPUT_ARCH(riscv)
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
 . = 0x40000000; .text : { *(.text*) *(.rodata*) } :text
 . = 0x40010000; .data : { *(.data*) *(.sdata*) } :data
 .bss : { *(.bss*) *(.sbss*) *(COMMON) } :data
 /DISCARD/ : { *(.comment) *(.note*) }
}
