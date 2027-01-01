[BITS 16]
[ORG 0x8000]

; ─── Compile-time constants ──────────────────────────────────────────────────
; KERNEL_SECTORS comes from the Makefile: the real size of kernel.bin, starting at sector 6 (LBA 5)
CHUNK_SEG       equ 0x1000              ; Physical 0x10000: one read at a time goes here, then moves above 1 MB
CHUNK_SECTORS   equ 64                  ; 32 KB: never crosses a 64 KB DMA boundary
KERNEL_FINAL    equ 0x100000            ; Kernel final address (1 MB)
E820_BUF        equ 0x9800              ; E820 map (VBE buffers: 0x9200-0x94FF)
EDID_BUF        equ 0x9500              ; the monitor's own description, 128 bytes; zero if it gave none
MODE_LIST       equ 0x9580              ; word count, then width and height of every 32-bit mode (vbe.c logs them)
MODE_LIST_MAX   equ 128                 ; ends at 0x9782
E820_MAX        equ 64                  ; 64 * 24 bytes = 0x600 -> ends at 0x9E00, below 0x10000

; Segment Selectors for GDT
CODE_SEG        equ gdt_code - gdt_start
DATA_SEG        equ gdt_data - gdt_start

start:
    ; DL contains boot drive from Stage 1
    mov [boot_drive], dl

    ; Set segments
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax

    ; Clear boot_info_t struct (32 bytes at 0x7E00)
    mov di, 0x7E00
    mov cx, 16      ; 16 words = 32 bytes
    cld
    rep stosw

    ; Print greeting
    mov si, msg_stage2
    call print_string

    ; Detect Memory (E820)
    mov si, msg_e820
    call print_string
    call detect_memory_e820

    ; Enable A20 line: BIOS first, then "Fast A20" (checked in load_kernel)
    mov ax, 0x2401
    int 0x15
    in al, 0x92
    test al, 2
    jnz .a20_done
    or al, 2
    and al, 0xFE                ; Bit 0 would reset the machine
    out 0x92, al
.a20_done:

    ; Load Kernel via CHS
    mov si, msg_load
    call print_string
    call load_kernel

    ; Setup VESA
    call setup_vesa

    ; Switch to Protected Mode
    mov si, msg_pmode
    call print_string_serial ; Print to serial because screen is VESA now!

    cli
    lgdt [gdt_descriptor]

    mov eax, cr0
    or eax, 0x1
    mov cr0, eax

    jmp CODE_SEG:init_pm

; -----------------------------------------------------------------------------
; 16-bit Subroutines
; -----------------------------------------------------------------------------
print_string_serial:
.loop_ser:
    lodsb
    cmp al, 0
    je .done_ser
    mov dx, 0x3F8
    out dx, al
    jmp .loop_ser
.done_ser:
    ret

print_string:
.loop:
    lodsb
    cmp al, 0
    je .done
    mov ah, 0x0E
    int 0x10
    jmp .loop
.done:
    ret

; =============================================================================
; STAGE 1.7 — VESA Setup
; =============================================================================
setup_vesa:
    xor ax, ax
    mov es, ax

    mov ax, 0x4F00
    mov di, 0x9200
    mov byte [di], 'V'
    mov byte [di+1], 'B'
    mov byte [di+2], 'E'
    mov byte [di+3], '2'
    int 0x10
    cmp ax, 0x004F
    jne .vesa_failed
    
    call read_edid
    call pick_best              ; The monitor's own resolution, or the largest mode that fits in it
    jnc .found

    ; Target 1: 1024x768x32
.fixed:
    mov byte [fixed_only], 1
    mov word [target_w], 1024
    mov word [target_h], 768
    mov byte [target_bpp], 32
    call find_mode
    jnc .found

    ; Target 2: 1024x768x24
    mov byte [target_bpp], 24
    call find_mode
    jnc .found

    ; Target 3: 800x600x32
    mov word [target_w], 800
    mov word [target_h], 600
    mov byte [target_bpp], 32
    call find_mode
    jnc .found

    ; Target 4: 800x600x24
    mov byte [target_bpp], 24
    call find_mode
    jnc .found

    jmp .vesa_failed

.found:
    ; Populate boot_info_t (0x7E00)
    movzx eax, word [vbe_mode]
    mov [0x7E0C], eax
    mov eax, [0x9428]
    mov [0x7E10], eax
    xor eax, eax
    mov ax, [0x9410]
    mov [0x7E14], eax
    mov ax, [0x9412]
    mov [0x7E18], eax
    mov ax, [0x9414]
    mov [0x7E1C], eax
    xor eax, eax
    mov al, [0x9419]
    mov [0x7E20], eax

    ; Set Mode
    mov ax, 0x4F02
    mov bx, [vbe_mode]
    or bx, 0x4000       ; Enable LFB
    int 0x10
    cmp ax, 0x004F
    je .set_ok
    mov dword [0x7E0C], 0
    cmp byte [fixed_only], 0
    je .fixed                   ; The chosen mode does not open: back to 1024x768
    jmp .vesa_failed
.set_ok:

    mov si, msg_vesa_ok
    call print_string_serial
    ret

.vesa_failed:
    mov si, msg_vesa_fail
    call print_string_serial
    ret

target_w dw 0
target_h dw 0
target_bpp db 0
fixed_only db 0

; Limits for pick_best from the first detailed timing of the EDID; 1024x768 if there is none
read_edid:
    mov di, EDID_BUF
    mov cx, (MODE_LIST - EDID_BUF) / 2 + 1
    xor ax, ax
    rep stosw
    mov word [target_w], 1024
    mov word [target_h], 768

    pusha
    mov ax, 0x4F15
    mov bl, 1
    xor cx, cx
    xor dx, dx
    mov di, EDID_BUF
    int 0x10
    cmp ax, 0x004F
    popa
    jne .done
    cmp dword [EDID_BUF], 0xFFFFFF00
    jne .done
    cmp word [EDID_BUF + 54], 0         ; Pixel clock 0: not a timing
    je .done
    movzx ax, byte [EDID_BUF + 58]
    and al, 0xF0
    shl ax, 4
    mov al, [EDID_BUF + 56]
    movzx bx, byte [EDID_BUF + 61]
    and bl, 0xF0
    shl bx, 4
    mov bl, [EDID_BUF + 59]
    cmp ax, 800
    jb .done
    cmp bx, 600
    jb .done
    cmp ax, 1920                        ; The kernel's limit (vbe.c)
    jbe .w_ok
    mov ax, 1920
.w_ok:
    cmp bx, 1200
    jbe .h_ok
    mov bx, 1200
.h_ok:
    mov [target_w], ax
    mov [target_h], bx
.done:
    ret

; Largest 32-bit mode within target_w x target_h -> vbe_mode, its info at 0x9400; carry = none
pick_best:
    mov dword [best_area], 0
    push ds
    lds si, [0x920E]
.mode_loop:
    mov cx, [si]
    cmp cx, 0xFFFF
    je .end
    add si, 2
    pusha
    mov ax, 0x4F01
    mov di, 0x9400
    push cs
    pop es
    int 0x10
    cmp ax, 0x004F
    jne .next
    mov ax, [es:di]
    and ax, 0x0091
    cmp ax, 0x0091
    jne .next
    cmp byte [es:di + 0x19], 32
    jne .next
    mov ax, [es:di + 0x12]
    mov dx, [es:di + 0x14]

    mov bx, [es:MODE_LIST]
    cmp bx, MODE_LIST_MAX
    jae .listed
    inc word [es:MODE_LIST]
    shl bx, 2
    mov [es:bx + MODE_LIST + 2], ax
    mov [es:bx + MODE_LIST + 4], dx
.listed:
    cmp ax, [cs:target_w]
    ja .next
    cmp dx, [cs:target_h]
    ja .next
    movzx eax, ax
    movzx edx, dx
    imul eax, edx
    cmp eax, [cs:best_area]
    jbe .next
    mov [cs:best_area], eax
    mov [cs:vbe_mode], cx
.next:
    popa
    jmp .mode_loop
.end:
    pop ds
    cmp dword [best_area], 0
    je .none
    mov cx, [vbe_mode]
    mov ax, 0x4F01
    mov di, 0x9400
    int 0x10
    clc
    ret
.none:
    stc
    ret

best_area dd 0

find_mode:
    mov ax, ds
    push ax
    lds si, [0x920E] ; Load VideoModePtr to DS:SI

.mode_loop:
    mov cx, [si]
    cmp cx, 0xFFFF
    je .mode_not_found
    add si, 2

    pusha
    mov ax, 0x4F01
    mov di, 0x9400
    push cs
    pop es
    int 0x10
    cmp ax, 0x004F
    jne .next_mode_pop

    mov ax, [es:di + 0x00]
    and ax, 0x0091
    cmp ax, 0x0091
    jne .next_mode_pop

    ; Check against targets
    mov ax, [cs:target_w]
    cmp word [es:di + 0x12], ax
    jne .next_mode_pop
    mov ax, [cs:target_h]
    cmp word [es:di + 0x14], ax
    jne .next_mode_pop
    mov al, [cs:target_bpp]
    cmp byte [es:di + 0x19], al
    jne .next_mode_pop

    ; Match Found!
    popa
    pop ax
    mov ds, ax
    mov [vbe_mode], cx

    ; Get info again for ES:DI = 0:0x9400
    mov ax, 0x4F01
    mov di, 0x9400
    int 0x10
    
    clc ; Clear carry = success
    ret

.next_mode_pop:
    popa
    jmp .mode_loop

.mode_not_found:
    pop ax
    mov ds, ax
    stc ; Set carry = fail
    ret


; =============================================================================
; STAGE 1.5 — BIOS E820 Memory Detection
; =============================================================================
detect_memory_e820:
    mov di, E820_BUF            ; ES:DI = entry buffer
    xor ebx, ebx                ; Continuation marker (start at 0)
    xor ebp, ebp                ; EBP = entry count
    mov edx, 0x534D4150         ; EDX = 'SMAP' (0x534D4150)
    mov eax, 0x0000E820         ; EAX = 0xE820
    mov dword [es:di + 20], 1   ; Default ACPI 3.0 extended attribute = 1
    mov ecx, 24                 ; Request 24 bytes
    int 0x15
    jc .e820_failed             ; Carry flag set on first call = unsupported
    cmp eax, 0x534D4150         ; Must return 'SMAP' in EAX
    jne .e820_failed

.e820_loop:
    inc ebp                     ; Valid entry -> count++
    cmp ebx, 0                  ; EBX == 0 means end of list
    je .e820_done
    cmp ebp, E820_MAX           ; Buffer full: the rest of the map is ignored
    jae .e820_done
    add di, 24                  ; Advance destination buffer by 24 bytes
    mov eax, 0x0000E820         ; Reset EAX = 0xE820
    mov dword [es:di + 20], 1   ; Default ACPI 3.0 attribute = 1
    mov ecx, 24                 ; Request 24 bytes
    mov edx, 0x534D4150         ; Reset EDX = 'SMAP'
    int 0x15
    jnc .e820_loop              ; Carry clear -> process next entry

.e820_done:
    mov dword [0x7E00], 0x5A455255 ; Boot info magic "ZERU"
    mov [0x7E04], ebp              ; Entry count
    mov dword [0x7E08], E820_BUF   ; E820 map pointer
    ret

.e820_failed:
    mov dword [0x7E00], 0x00000000 ; Magic = 0 (Failed)
    mov dword [0x7E04], 0
    mov dword [0x7E08], 0
    ret

; =============================================================================
; Load Kernel via CHS (INT 13h AH=02h)
; =============================================================================
; The kernel may be bigger than the free memory below 1 MB: every chunk is copied
; to its final address before the next one is read.
load_kernel:
    ; With A20 off 0x100500 aliases 0x000500 and the copy would destroy low memory
    call big_es
    mov edi, 0x100500
    mov dword [0x0500], 0
    mov dword [es:edi], 0x5A5AA5A5
    cmp dword [0x0500], 0x5A5AA5A5
    mov si, msg_a20
    je disk_error.show
    sti
    xor di, di                  ; ES:DI = 0:0 for BIOSes that return a wrong table otherwise

    ; Drive geometry
    mov ah, 0x08
    mov dl, [boot_drive]
    int 0x13
    jc disk_error
    and cl, 0x3F
    mov [SectorsPerTrack], cl
    mov [LastHead], dh          ; 255 is valid: adding one would overflow

    mov ch, 0                   ; Cylinder 0, Head 0, Sector 6
    mov dh, 0
    mov cl, 6

.read_loop:
    cmp word [left], 0
    je .done

    ; Up to the end of the track, the chunk or the kernel, whichever is first
    mov al, [SectorsPerTrack]
    sub al, cl
    inc al
    cmp al, [max_count]
    jbe .fits_chunk
    mov al, [max_count]
.fits_chunk:
    xor ah, ah
    cmp ax, [left]
    jbe .fits_kernel
    mov ax, [left]
.fits_kernel:
    mov [count], ax

    mov si, 3                   ; Up to 3 tries (POPA does not change the carry flag)
.try:
    mov ax, CHUNK_SEG
    mov es, ax
    xor bx, bx
    mov al, [count]
    mov ah, 0x02
    mov dl, [boot_drive]
    pusha
    int 0x13
    popa
    jnc .read_ok
    pusha
    xor ah, ah                  ; Reset the drive (DL), then retry
    int 0x13
    popa
    dec si
    jnz .try
    cmp byte [max_count], 1     ; Some BIOSes only read single sectors reliably
    je disk_error
    mov byte [max_count], 1
    jmp .read_loop

.read_ok:
    push cx
    call big_es                 ; Again each time: the BIOS may have reset the segment limit
    mov ax, CHUNK_SEG
    mov ds, ax
    xor esi, esi
    mov edi, [cs:dest]
    movzx ecx, word [cs:count]
    shl ecx, 7                  ; Sectors -> dwords
    cld
    a32 rep movsd
    xor ax, ax
    mov ds, ax
    mov [dest], edi
    sti
    pop cx

    mov ax, [count]
    sub [left], ax
    add cl, al                  ; Advance CHS
    cmp cl, [SectorsPerTrack]
    jbe .read_loop
    mov cl, 1
    inc dh
    jz .next_cylinder           ; 256 heads: DH wrapped
    cmp dh, [LastHead]
    jbe .read_loop
.next_cylinder:
    mov dh, 0
    inc ch
    jmp .read_loop

.done:
    xor ax, ax
    mov es, ax
    ret

; ES = base 0, limit 4 GB in real mode ("unreal mode"). Returns with interrupts off
big_es:
    cli
    lgdt [gdt_descriptor]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp short .pm
.pm:
    mov bx, DATA_SEG
    mov es, bx
    and al, 0xFE
    mov cr0, eax
    jmp short .rm
.rm:
    xor bx, bx
    mov es, bx
    ret

disk_error:
    mov si, msg_disk_error
.show:
    call print_string
.halt:
    hlt
    jmp .halt

SectorsPerTrack db 0
LastHead db 0
max_count db CHUNK_SECTORS
left dw KERNEL_SECTORS
count dw 0
dest dd KERNEL_FINAL

; -----------------------------------------------------------------------------
; Data Section
; -----------------------------------------------------------------------------
boot_drive      db 0
msg_stage2      db "Stage2 Loaded.", 13, 10, 0
msg_e820        db "E820 OK.", 13, 10, 0
msg_load        db "Loading kernel...", 13, 10, 0
msg_pmode       db "Switching to PMode...", 13, 10, 0
msg_disk_error  db "Disk error!", 13, 10, 0
msg_a20         db "A20 error!", 13, 10, 0
msg_vesa_ok     db "VESA OK.", 13, 10, 0
msg_vesa_fail   db "VESA Failed! Booting VGA Text.", 13, 10, 0
vbe_mode        dw 0

; -----------------------------------------------------------------------------
; Global Descriptor Table (GDT)
; -----------------------------------------------------------------------------
align 16
gdt_start:
    ; Null Descriptor (0x00)
    dd 0x00000000
    dd 0x00000000

gdt_code:
    ; Code Segment (0x08) - Base: 0, Limit: 4GB
    dw 0xFFFF       ; Limit (bits 0-15)
    dw 0x0000       ; Base (bits 0-15)
    db 0x00         ; Base (bits 16-23)
    db 10011010b    ; Access byte (Present, Ring 0, Executable, Readable)
    db 11001111b    ; Flags (32-bit, 4KB granularity) & Limit (bits 16-19)
    db 0x00         ; Base (bits 24-31)

gdt_data:
    ; Data Segment (0x10) - Base: 0, Limit: 4GB
    dw 0xFFFF       ; Limit
    dw 0x0000       ; Base
    db 0x00         ; Base
    db 10010010b    ; Access byte (Present, Ring 0, Writable)
    db 11001111b    ; Flags & Limit
    db 0x00         ; Base

gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1  ; Limit (Size of GDT)
    dd gdt_start                ; Base Address of GDT

; =============================================================================
; 32-bit Protected Mode Entry Point
; =============================================================================
[BITS 32]
init_pm:
    ; Initialize segment registers
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Set up a new stack
    mov esp, 0x90000
    mov ebp, esp

    ; Jump to Kernel
    push dword 0x7E00                   ; Argument 1: boot_info_t pointer
    push dword 0x00000000               ; Dummy return address
    jmp CODE_SEG:KERNEL_FINAL

; Stage 1 loads exactly 4 sectors: NASM stops here if Stage 2 outgrows them
times 2048 - ($ - $$) db 0
