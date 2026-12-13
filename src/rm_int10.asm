; rm_int10.asm - call bios int 10h from 32-bit protected mode.
;
; real hardware (laptops, desktops booted in bios/csm mode) has no bochs vbe, but its
; video bios speaks vesa vbe through int 10h. int 10h only runs in real mode, so this
; blob drops to real mode, does the call and comes back. gfx.c copies it to 0x7000
; and calls it like a void function; the registers go in and out through RM_REGS.
;
; needs: paging off, a20 on, the loader's gdt still in memory (the kernel's idt already
; depends on it). pic irqs are masked during the call because in real mode the
; remapped irq vectors would land on random bios ivt entries.

BITS 32
ORG 0x7000

RM_REGS  equ 0x6F00        ; eax, ebx, ecx, edx, esi, edi (dwords), es (word) - see gfx.c
RM_STACK equ 0x6000        ; real-mode stack grows down from here (0x500..0x6000 is free)

entry:
    pushfd
    pushad
    mov [saved_esp], esp
    sgdt [saved_gdt]
    sidt [saved_idt]
    mov ax, cs
    mov [saved_cs], ax
    mov ax, ds
    mov [saved_ds], ax
    mov ax, es
    mov [saved_es], ax
    mov ax, fs
    mov [saved_fs], ax
    mov ax, gs
    mov [saved_gs], ax
    mov ax, ss
    mov [saved_ss], ax
    cli
    in al, 0x21
    mov [saved_pic1], al
    in al, 0xA1
    mov [saved_pic2], al
    mov al, 0xFF
    out 0x21, al
    out 0xA1, al
    lgdt [tgdt_desc]
    jmp 0x08:pm16

BITS 16
pm16:                       ; 16-bit protected mode: load 64k-limit segments before leaving
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov eax, cr0
    and al, 0xFE
    mov cr0, eax
    jmp 0:rm

rm:
    xor ax, ax
    mov ds, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov sp, RM_STACK
    o32 lidt [rm_idt]
    mov es, [RM_REGS + 24]
    mov eax, [RM_REGS + 0]
    mov ebx, [RM_REGS + 4]
    mov ecx, [RM_REGS + 8]
    mov edx, [RM_REGS + 12]
    mov esi, [RM_REGS + 16]
    mov edi, [RM_REGS + 20]
    int 0x10
    cli
    mov [cs:RM_REGS + 0], eax   ; cs = 0 here; the bios may have changed ds
    mov [cs:RM_REGS + 4], ebx
    mov [cs:RM_REGS + 8], ecx
    mov [cs:RM_REGS + 12], edx
    mov [cs:RM_REGS + 16], esi
    mov [cs:RM_REGS + 20], edi
    mov [cs:RM_REGS + 24], es
    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, RM_STACK
    o32 lgdt [saved_gdt]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    movzx eax, word [saved_cs]  ; far return into the kernel's own code selector
    push eax
    push dword pm32
    o32 retf

BITS 32
pm32:
    mov ax, [saved_ds]
    mov ds, ax
    mov ax, [saved_es]
    mov es, ax
    mov ax, [saved_fs]
    mov fs, ax
    mov ax, [saved_gs]
    mov gs, ax
    mov ax, [saved_ss]
    mov ss, ax
    mov esp, [saved_esp]
    lidt [saved_idt]
    mov al, [saved_pic1]
    out 0x21, al
    mov al, [saved_pic2]
    out 0xA1, al
    popad
    popfd
    ret

align 8
tgdt:
    dq 0
    dw 0xFFFF, 0
    db 0, 0x9A, 0x00, 0     ; 0x08: 16-bit code, base 0, limit 64k
    dw 0xFFFF, 0
    db 0, 0x92, 0x00, 0     ; 0x10: 16-bit data, base 0, limit 64k
tgdt_desc:
    dw tgdt_desc - tgdt - 1
    dd tgdt
rm_idt:
    dw 0x3FF
    dd 0
saved_gdt:  dw 0
            dd 0
saved_idt:  dw 0
            dd 0
saved_esp:  dd 0
saved_cs:   dw 0
saved_ds:   dw 0
saved_es:   dw 0
saved_fs:   dw 0
saved_gs:   dw 0
saved_ss:   dw 0
saved_pic1: db 0
saved_pic2: db 0
