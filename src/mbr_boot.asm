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
;   3. Reads it into a low staging buffer (0x10000) since real mode can't
;      cleanly address 1MB+ without the classic (and fragile) A20 segment
;      wraparound trick.
;   4. Enables the A20 line, sets up a flat GDT, enters 32-bit protected mode.
;   5. Copies the loaded image from the staging buffer up to 0x1000000 (16MB),
;      which is where the kernel's linker script expects to run (`. = 16M;`
;      in linker.ld -- must match).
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
STAGING_SEGMENT        equ 0x1000   ; 0x1000:0x0000 = physical 0x10000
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

    ; --- Read the kernel image via ATA PIO (primary bus, master drive) ---
    ; Assumes the install target is the primary master -- true for the
    ; simple single-disk case installtod targets.
    mov ax, STAGING_SEGMENT
    mov es, ax
    xor bx, bx                  ; es:bx = destination = 0x1000:0x0000

    mov eax, KERNEL_START_LBA
    mov cx, [kernel_sector_count_patch]
    call ata_read_sectors_lba28

    mov si, msg_ok
    call print_string

    ; --- Enable A20 (fast gate, port 0x92) ---
    in al, 0x92
    or al, 2
    out 0x92, al

    ; --- Enter protected mode ---
    cli
    lgdt [gdt_descriptor]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp CODE_SEG:protected_mode_entry

; ----------------------------------------------------------------------------
; ata_read_sectors_lba28
;   in:  eax = starting LBA, cx = sector count, es:bx = destination buffer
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
    mov [es:bx], ax
    add bx, 2
    loop .read_word
    mov ax, es
    add ax, 0x20     ; Advance segment by 512 bytes (0x20 * 16 = 512)
    mov es, ax
    xor bx, bx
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
msg_ok: db "OK, entering protected mode...", 13, 10, 0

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
kernel_sector_count_patch: dw 0
kernel_byte_count_patch:   dd 0
kernel_entry_offset_patch: dd 0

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

    ; --- Copy the loaded kernel image from the staging buffer (0x10000)
    ; up to 0x1000000, where it's linked to run. ---
    mov ecx, [kernel_byte_count_patch]

    mov esi, 0x10000
    mov edi, KERNEL_LOAD_ADDR
    add ecx, 3
    shr ecx, 2                     ; round up to whole dwords
    rep movsd

    ; CHECKPOINT 2: prove the copy loop finished.
    mov word [0xB8002], 0x2F43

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
times 446 - ($ - $$) db 0
times 64 db 0
dw 0xAA55
