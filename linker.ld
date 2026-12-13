ENTRY(_start)

SECTIONS
{
    . = 16M;                 /* above the low memory uefi firmware often reserves */
    _kernel_image_start = .;

    .multiboot : {
        KEEP(*(.multiboot_header))
    }

    .text : {
        *(.text .text.*)
    }



    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }

    _kernel_image_end = .;

    .bss : { *(.bss .bss.*) *(COMMON) }
    _kernel_bss_end = .;
}

/* the custom mbr loader (mbr_boot.asm) zeroes only BSS_ZERO_WINDOW_BYTES after the image */
ASSERT(_kernel_bss_end - _kernel_image_end <= 0x2000000, "bss outgrew the mbr zero window")
