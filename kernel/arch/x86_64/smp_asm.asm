; =============================================================================
; ZeruX OS — Diğer çekirdeklerin başlangıç kodu ve APIC kesme girişleri (x86_64)
; File: kernel/arch/x86_64/smp_asm.asm
; =============================================================================
; SIPI alan çekirdek 16 bit gerçek kipte, 0x6000 fiziksel adresinde başlar.
; context.c bu parçayı oraya kopyalar ve ap_tramp_params alanını doldurur;
; adresler bu yüzden AP_BASE'e göre hesaplanır.
; =============================================================================

AP_BASE equ 0x6000                       ; context.c: AP_TRAMP_PHYS
%define AT(x) (AP_BASE + ((x) - ap_tramp_start))

global ap_tramp_start
global ap_tramp_params
global ap_tramp_end
global smp_ipi_stub
global smp_spurious_stub
global watchdog_stub
extern g_lapic
extern watchdog_tick

section .text
[BITS 16]
ap_tramp_start:
    cli
    cld
    xor ax, ax
    mov ds, ax
    o32 lgdt [AT(ap_gdtr)]
    mov eax, cr0
    or al, 1                             ; CR0.PE
    mov cr0, eax
    jmp dword 0x08:AT(ap_pm32)

[BITS 32]
ap_pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov eax, [AT(ap_tramp_params) + 8]   ; CR4 (PAE)
    mov cr4, eax
    mov eax, [AT(ap_tramp_params)]       ; CR3
    mov cr3, eax
    mov ecx, 0xC0000080                  ; EFER: LME, NXE
    rdmsr
    or eax, [AT(ap_tramp_params) + 24]
    wrmsr
    mov eax, [AT(ap_tramp_params) + 16]  ; CR0 (sayfalama + önbellek açık)
    mov cr0, eax
    jmp 0x18:AT(ap_lm64)

[BITS 64]
ap_lm64:
    mov rsp, [abs AT(ap_tramp_params) + 32]
    mov rcx, [abs AT(ap_tramp_params) + 40]
    xor ebp, ebp
    jmp rcx

align 8
ap_gdt:
    dq 0
    dq 0x00CF9A000000FFFF                ; 0x08: 32 bit kod
    dq 0x00CF92000000FFFF                ; 0x10: veri
    dq 0x00AF9A000000FFFF                ; 0x18: 64 bit kod
ap_gdtr:
    dw 31
    dd AT(ap_gdt)

align 8
ap_tramp_params:
    dq 0, 0, 0, 0, 0, 0                  ; CR3, CR4, CR0, EFER, RSP, giriş
ap_tramp_end:

default rel
; "İş var" kesmesi: tek görevi hlt'yi bitirmek. İşi smp_ap_main döngüsü yapar
smp_ipi_stub:
    push rax
    mov rax, [g_lapic]
    mov dword [rax + 0xB0], 0            ; EOI
    pop rax
    iretq

; Nöbetçi çekirdeğin APIC sayacı (watchdog.c)
watchdog_stub:
    push rax
    push rcx
    push rdx
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    cld
    call watchdog_tick
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rax
    iretq

; Sahte APIC kesmesi EOI istemez
smp_spurious_stub:
    iretq
