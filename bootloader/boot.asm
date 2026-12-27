; =============================================================================
; ZeruX OS — Stage 1 Bootloader (boot.asm)
; =============================================================================
;
; This file is the Master Boot Record (MBR). The BIOS loads it to physical
; address 0x7C00 and hands control here. We are in 16-bit REAL MODE.
;
; Execution flow:
;   1.  Initialize CPU registers & stack (real mode)
;   2.  Load Stage 2 Bootloader from disk → temporary buffer at 0x8000
;   3.  Jump to Stage 2 (0x8000)
;
; Assembled with:  nasm -f bin boot.asm -o boot.bin
; =============================================================================

[BITS 16]       ; Assemble as 16-bit code (real mode)
[ORG  0x7C00]   ; Tell NASM: our code is loaded at physical address 0x7C00

; ─── Compile-time constants ──────────────────────────────────────────────────
STAGE2_SECTORS  equ 4          ; Number of 512-byte sectors to read for Stage 2
STAGE2_SEG      equ 0x0800     ; 0x0800 * 16 = 0x8000

; =============================================================================
; STAGE 1 — Real Mode Initialization
; =============================================================================
    jmp short start
    nop
    times 62 - ($ - $$) db 0    ; Some BIOSes write drive data over bytes 3-61 of a USB stick (a FAT BPB normally lives there)

start:
    cli                         ; Disable hardware interrupts while we set up
    xor ax, ax                  ; AX = 0
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00              ; Stack Pointer at 0x7C00
    sti                         ; Re-enable interrupts

    mov [boot_drive], dl        ; Save boot drive

; =============================================================================
; Load Stage 2 from Disk (Sectors 2..5)
; =============================================================================
load_stage2:
    mov ax, STAGE2_SEG
    mov es, ax                  ; ES = 0x0800 → read buffer base at physical 0x8000
    xor bx, bx                  ; ES:BX = 0x0800:0000 = physical 0x8000

    mov di, 3                   ; Try up to 3 times (real drives may fail the first read)
.try:
    mov ah, 0x02                ; BIOS Read Sectors
    mov al, STAGE2_SECTORS      ; Number of sectors
    mov ch, 0x00                ; Cylinder 0
    mov cl, 0x02                ; Sector 2 (Sector 1 is MBR)
    mov dh, 0x00                ; Head 0
    mov dl, [boot_drive]        ; Drive number
    int 0x13
    jnc .loaded                 ; Carry clear = success
    dec di
    jz disk_error
    xor ah, ah                  ; Reset the drive, then retry
    int 0x13
    jmp .try

.loaded:
    ; Jump to Stage 2
    jmp 0x0000:0x8000

disk_error:
    mov ah, 0x0E
    mov al, 'E'
    int 0x10
.halt:
    hlt
    jmp .halt

boot_drive db 0

; =============================================================================
; BOOT SIGNATURE & PARTITION TABLE
; =============================================================================
times 440 - ($ - $$) db 0      ; Zero-pad code to byte 440
times 6 db 0                    ; Disk signature (random, written by the Makefile): the kernel finds the boot disk with it

; ── Partition 1: FAT32 Volume ────────────────────────────────────────────────
db 0x80                 ; Active: many BIOSes do not boot a USB stick without it
db 0x20, 0x21, 0x00     ; Starting CHS of LBA 2048 with 255 heads, 63 sectors: BIOSes guess the geometry from it
db 0x0C                 ; OS Type (0x0C = FAT32 LBA)
db 0x34, 0x30, 0x04     ; Ending CHS of LBA 67583
dd 2048                 ; Starting LBA (1 MB; same as FAT_LBA in Makefile)
dd 65536                ; Sector count (32 MB FAT32 volume)

; ── Partition 2 (Empty) ──────────────────────────────────────────────────────
times 16 db 0
; ── Partition 3 (Empty) ──────────────────────────────────────────────────────
times 16 db 0
; ── Partition 4 (Empty) ──────────────────────────────────────────────────────
times 16 db 0

dw 0xAA55               ; Boot sector signature
