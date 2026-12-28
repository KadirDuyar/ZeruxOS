; =============================================================================
; ZeruX OS — Çekirdeğin ilk komutları (x86_64): 32 bit korumalı kipten uzun kipe
; File: kernel/arch/x86_64/start_asm.asm
; =============================================================================
; boot2.asm buraya (0x100000) 32 bit kipte, sayfalama kapalı atlar; [esp + 4]
; boot_info adresidir. Geçici tablolar ilk 4 GB'ı 2 MB'lık sayfalarla birebir
; haritalar; vmm_init kendi tablolarını kurunca kullanılmaz olurlar.
; =============================================================================

TABLES      equ 0x10000                 ; boot2'nin işi biten okuma tamponu; pmm ilk 1 MB'ı dağıtmaz
MSR_EFER    equ 0xC0000080

extern kernel_main

section .entry.start progbits alloc exec nowrite align=16
[BITS 32]
global kernel_start
kernel_start:
    cli
    cld
    mov esi, [esp + 4]                  ; boot_info

    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode
    mov eax, 0x80000001
    cpuid
    bt edx, 29                          ; LM
    jnc .no_long_mode
    mov ebp, edx                        ; NX biti aşağıda

    ; Tablolar: +0 en üst, +0x1000 GB'lar, +0x2000..0x5FFF dört dizin
    mov edi, TABLES
    xor eax, eax
    mov ecx, 0x6000 / 4
    rep stosd
    mov dword [TABLES], TABLES + 0x1000 + 3
    mov eax, TABLES + 0x2000 + 3
    mov edi, TABLES + 0x1000
    mov ecx, 4
.gb:
    mov [edi], eax
    add eax, 0x1000
    add edi, 8
    loop .gb
    mov eax, 0x83                       ; var, yazılabilir, 2 MB
    mov edi, TABLES + 0x2000
    mov ecx, 4 * 512
.big:
    mov [edi], eax
    add eax, 0x200000
    add edi, 8
    loop .big

    mov eax, cr4
    or eax, (1 << 5) | (1 << 9) | (1 << 10)     ; PAE, OSFXSR, OSXMMEXCPT (SSE)
    mov cr4, eax
    mov eax, TABLES
    mov cr3, eax
    mov ecx, MSR_EFER
    rdmsr
    or eax, 1 << 8                      ; LME
    bt ebp, 20
    jnc .no_nx
    or eax, 1 << 11                     ; NXE
.no_nx:
    wrmsr
    mov eax, cr0
    and eax, ~(1 << 2)                  ; EM kapalı
    or eax, (1 << 31) | (1 << 5) | (1 << 1)     ; PG, NE, MP
    mov cr0, eax
    lgdt [gdt_ptr]
    jmp 0x08:long_mode

.no_long_mode:
    mov esi, no_lm_text
    mov dx, 0x3F8
.char:
    lodsb
    test al, al
    jz .stop
    out dx, al
    jmp .char
.stop:
    hlt
    jmp .stop

[BITS 64]
long_mode:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    mov esp, 0x90000
    xor ebp, ebp
    mov edi, esi                        ; kernel_main(boot_info)
    call kernel_main
.halt:
    hlt
    jmp .halt

align 8
gdt:
    dq 0
    dq 0x00AF9A000000FFFF               ; 0x08: 64 bit kod
    dq 0x00CF92000000FFFF               ; 0x10: veri
gdt_ptr:
    dw $ - gdt - 1
    dd gdt
no_lm_text db 13, 10, "This CPU has no 64-bit mode: use the 32-bit ZeruX image.", 13, 10, 0
