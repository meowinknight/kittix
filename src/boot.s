.section .multiboot_header, "a"
.align 4
# Multiboot 1 Magic Header. flag bit 2 asks for a 32-bit linear framebuffer: uefi has
# no text mode, so there the kernel draws its console into it. bios boots keep real text
# mode because limine.conf says `textmode: yes`. qemu -kernel refuses the request, so
# build.py hands it kittix-qemu.bin, a copy with this flag cleared.
.long 0x1BADB002
.long 0x00000004
.long -(0x1BADB002 + 0x00000004)
.long 0, 0, 0, 0, 0      # address fields (unused: flag bit 16 is off)
.long 0                  # mode_type 0 = linear graphics
.long 0, 0, 32           # width, height (0 = bootloader's choice), depth

.section .text
.global _start
_start:
    mov $stack_top, %esp
    push %ebx                # multiboot info pointer
    push %eax                # multiboot magic (0x2BADB002), anything else from our own mbr
    call kernel_main
    cli
.Lhang:
    hlt
    jmp .Lhang


# IRQ0 (PIT timer) interrupt handler. Kept as a tiny hand-written stub
# instead of a C function so there's no reliance on compiler-generated
# interrupt-frame handling: just save every register, bump the tick
# counter, acknowledge the interrupt on the master PIC, restore, and
# return. pit_ticks is a plain uint32_t defined in kernel.c.
.section .text
.global irq0_handler
.extern pit_ticks
# every handler saves the interrupted code's data segments and loads the kernel's (0x10): a program
# runs with its own (0x23), and returning to it with the kernel's makes the cpu null them (real cpus
# then fault on the program's next memory access; qemu doesn't check, which hid this).
irq0_handler:
    push %ds
    push %es
    pusha
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    incl pit_ticks
    movb $0x20, %al
    outb %al, $0x20
    cld
    pushl 44(%esp)            # the interrupted code's cs: only a program's own code (ring 3) is pre-empted
    call prog_preempt         # a program that used its time slice gives way (src/prog.c)
    add $4, %esp
    popa
    pop %es
    pop %ds
    iret

.section .bss
.align 16
.global stack_bottom
stack_bottom:
    .skip 524288                # 512 kb: the javascript interpreter recurses (it guards the last 96 kb)
stack_top:


# IRQ1 (keyboard) and IRQ12 (mouse) stubs, used only while the gui is running.
# both just call ps2_irq() in input.c, which drains the 8042 into ring buffers.
# irq12 comes through the slave pic, so it needs an eoi on both pics.
.section .text
.global irq1_handler
.global irq12_handler
.extern ps2_irq
irq1_handler:
    push %ds
    push %es
    pusha
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    cld
    call ps2_irq
    movb $0x20, %al
    outb %al, $0x20
    popa
    pop %es
    pop %ds
    iret

irq12_handler:
    push %ds
    push %es
    pusha
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    cld
    call ps2_irq
    movb $0x20, %al
    outb %al, $0xA0
    outb %al, $0x20
    popa
    pop %es
    pop %ds
    iret
