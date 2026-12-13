; ============================================================================
; Kittix custom MBR bootloader (Stage 1+2, single sector)
; ============================================================================
; This is NOT Limine. It's a minimal, self-written boot sector that:
;   1. Loads in real mode at 0x7C00 (standard BIOS boot sector location)
;   2. Reads the raw flat Kittix kernel image from disk via ATA PIO (LBA28),
;      directly through port I/O -- no BIOS int13h, no filesystem parsing.
;      The kernel is stored as a raw byte blob starting at a fixed LBA
;      (KERNEL_START_LBA below), NOT inside a filesystem. installtod (running
;      inside Kittix) writes it there directly when it installs.
;   3. Enables A20 and switches to "unreal mode" (es keeps a flat 4GB limit
;      back in real mode), then reads each sector straight to 0x1000000
;      (16MB), where the kernel's linker script expects to run (`. = 16M;`
;      in linker.ld -- must match). The old way, staging the whole image at
;      0x10000, ran over video memory and the BIOS once the kernel passed
;      ~576KB.
;   4. Enters 32-bit protected mode.
;   5. (no copy needed any more)
;   6. Zero-fills a window right after the copied image, standing in for
;      what a real ELF loader would do for .bss (our kernel's 5MB heap
;      lives there and must start zeroed, same contract as kmalloc relies on
;      everywhere else).
;   7. Jumps to 0x1000000 + kernel_entry_offset_patch, i.e. the real _start
;      in boot.s (NOT 0x1000000 itself -- that's the Multiboot header).
;
; Three fields below are meant to be patched by installtod at install time,
; after this blob is assembled once at build time and embedded into the
; running kernel as a byte array:
;   - KERNEL_SECTOR_COUNT (word at kernel_sector_count_patch): number of
;     512-byte sectors to read for the kernel image. installtod computes
;     this from the actual size of the raw kernel blob it's installing.
;   - kernel_byte_count_patch (dword): exact byte length of the raw kernel
;     image, used to know how far to copy and where the BSS zero-fill
;     window starts.
;   - kernel_entry_offset_patch (dword): offset of _start relative to the
;     start of the raw image. The image begins with the Multiboot header
;     (not _start -- see linker.ld), so this tells step 7 below where to
;     actually jump.
;   - Everything else is fixed/hardcoded since the layout is fully under our
;     own control (we define both sides of this contract).
; ============================================================================

BITS 16
ORG 0x7C00

KERNEL_START_LBA      equ 1        ; kernel blob starts right after the MBR sector
KERNEL_LOAD_ADDR        equ 0x1000000 ; must match linker.ld's `. = 16M;`
BSS_ZERO_WINDOW_BYTES equ 0x2000000 ; zero 32MB after the image (bss: back buffer, heap, usb + web buffers; linker.ld asserts it fits)

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

    mov [boot_drive], dl       ; BIOS passes boot drive number in DL

    mov si, msg_loading
    call print_string

    ; --- Enable A20 (fast gate, port 0x92) ---
    in al, 0x92
    or al, 2
    out 0x92, al

    ; --- Unreal mode: load es with the flat 4GB data descriptor, drop back to real mode.
    ; es keeps its 4GB limit, so [es:edi] reaches 16MB. Interrupts stay off until protected mode.
    cli
    lgdt [gdt_descriptor]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    mov bx, DATA_SEG
    mov es, bx
    and al, 0xFE
    mov cr0, eax
    xor bx, bx
    mov es, bx                  ; base 0 again; the cached 4GB limit stays

    ; --- Read the kernel image via ATA PIO (primary bus, master drive) ---
    ; Assumes the install target is the primary master -- true for the
    ; simple single-disk case installtod targets.
    mov edi, KERNEL_LOAD_ADDR
    mov eax, KERNEL_START_LBA
    mov cx, [kernel_sector_count_patch]
    call ata_read_sectors_lba28

    ; --- Enter protected mode ---
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp CODE_SEG:protected_mode_entry

; ----------------------------------------------------------------------------
; ata_read_sectors_lba28
;   in:  eax = starting LBA, cx = sector count, es:edi = destination (unreal mode)
;   Reads sectors from the primary ATA bus, master drive, via PIO polling.
;   Real-mode only; safe because ATA PIO is plain port I/O, not memory-mapped.
; ----------------------------------------------------------------------------
ata_read_sectors_lba28:
    push ax
    push cx
    push dx
.next_sector:
    cmp cx, 0
    je .done

    push cx                     ; cx first: the LBA (eax) must be on top for the pop/push below
    push eax

    mov edx, eax
    mov dx, 0x1F6
    mov al, dh
    shr eax, 24
    and al, 0x0F
    or al, 0xE0                ; LBA mode, master drive
    out dx, al

    mov dx, 0x1F2
    mov al, 1                   ; sector count = 1 (we loop one at a time)
    out dx, al

    pop eax                     ; restore LBA
    push eax

    mov dx, 0x1F3
    out dx, al                  ; LBA bits 0-7

    mov dx, 0x1F4
    mov ecx, eax
    shr ecx, 8
    mov al, cl
    out dx, al                  ; LBA bits 8-15

    mov dx, 0x1F5
    mov ecx, eax
    shr ecx, 16
    mov al, cl
    out dx, al                  ; LBA bits 16-23

    mov dx, 0x1F7
    mov al, 0x20                ; READ SECTORS command
    out dx, al

.wait_ready:
    in al, dx
    test al, 0x08                ; DRQ set?
    jz .wait_ready

    mov dx, 0x1F0
    mov cx, 256                  ; 256 words = 512 bytes
.read_word:
    in ax, dx
    mov [es:edi], ax
    add edi, 2
    loop .read_word
    pop eax
    pop cx
    inc eax
    dec cx
    jmp .next_sector

.done:
    pop dx
    pop cx
    pop ax
    ret

; ----------------------------------------------------------------------------
print_string:
    pusha
    mov ah, 0x0E
.loop:
    lodsb
    cmp al, 0
    je .end
    int 0x10
    jmp .loop
.end:
    popa
    ret

boot_drive: db 0
msg_loading: db "Kittix bootloader: reading kernel...", 13, 10, 0

; ----------------------------------------------------------------------------
; GDT: flat 4GB code + data segments, matches what boot.s / kernel_main
; already expects from Limine's own flat descriptors.
; ----------------------------------------------------------------------------
gdt_start:
    dq 0                          ; null descriptor
gdt_code:
    dw 0xFFFF, 0
    db 0, 10011010b, 11001111b, 0
gdt_data:
    dw 0xFFFF, 0
    db 0, 10010010b, 11001111b, 0
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

CODE_SEG equ gdt_code - gdt_start
DATA_SEG equ gdt_data - gdt_start

; These fields are patched by installtod after assembly, by overwriting
; these bytes directly in the embedded byte array before writing the boot
; sector to disk. They MUST stay outside byte range 446-509 (the classic MBR
; partition table region) -- installtod also writes a partition entry there
; and zeroes the rest of that region, which would silently wipe these
; fields if they overlapped it.
BITS 32
protected_mode_entry:
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x90000

    ; CHECKPOINT 1: prove we made it into 32-bit protected mode at all.
    ; Writes green 'P' directly to the top-left of VGA text memory.
    mov word [0xB8000], 0x2F50

    ; --- Zero-fill the BSS window right after the copied image ---
    mov edi, KERNEL_LOAD_ADDR
    add edi, [kernel_byte_count_patch]
    mov ecx, BSS_ZERO_WINDOW_BYTES / 4
    xor eax, eax
    rep stosd

    ; CHECKPOINT 3: prove the zero-fill finished.
    mov word [0xB8004], 0x2F5A

    ; --- Jump to the kernel's real entry point ---
    ; NOTE: KERNEL_LOAD_ADDR is the start of the raw image blob, but that
    ; blob begins with the Multiboot header (linker.ld puts .multiboot
    ; before .text so Limine can find it on the ISO boot path) -- it is
    ; NOT _start. Jumping straight to KERNEL_LOAD_ADDR executes the
    ; Multiboot magic bytes as code and crashes almost immediately.
    ; kernel_entry_offset_patch holds _start's offset from the start of
    ; the image, patched by installtod, so we jump to the right place.
    mov eax, KERNEL_LOAD_ADDR
    add eax, [kernel_entry_offset_patch]

    ; CHECKPOINT 4: prove we're about to jump.
    mov word [0xB8006], 0x2F4A

    jmp eax

; installtod writes the partition table over bytes 446-509, so all code must end before it.
; (nasm stops with a negative "times" count if it ever grows past that.)
; The patch fields sit at fixed offsets 436-445 (installtod writes them there), right before the table.
times 436 - ($ - $$) db 0
BITS 16
kernel_sector_count_patch: dw 0     ; offset 436
kernel_byte_count_patch:   dd 0     ; offset 438
kernel_entry_offset_patch: dd 0     ; offset 442
times 64 db 0
dw 0xAA55
