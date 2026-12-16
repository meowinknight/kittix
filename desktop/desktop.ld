/* the desktop: like programs/prog.ld, plus where its stack may grow down to (js.c stops a script before that) */
ENTRY(_start)
SECTIONS
{
    . = 0x04000000;
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    stack_bottom = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
ASSERT(stack_bottom < 0x04F00000, "no room left for the desktop's stack")
