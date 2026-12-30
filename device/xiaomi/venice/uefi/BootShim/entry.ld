ENTRY(_start)
SECTIONS {
    . = 0;
    .text : { KEEP(*(.text.head)) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) *(.bss*) *(COMMON) }
    ASSERT(SIZEOF(.data) == 0, "no writable globals")
    ASSERT(. <= 0x10000, "stack overlaps code")
    /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }
}
