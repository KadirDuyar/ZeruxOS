; =============================================================================
; ZeruX OS — Diğer çekirdeklerin başlangıç kodu ve APIC kesme girişleri
; File: kernel/arch/x86/smp_asm.asm
; =============================================================================
; SIPI alan çekirdek 16 bit gerçek modda, 0x6000 fiziksel adresinde başlar.
; smp.c bu parçayı oraya kopyalar ve ap_tramp_params alanını doldurur.
; Etiketler kernel adresleriyle bağlandığından adresler AP_BASE'e göre hesaplanır.
; =============================================================================

AP_BASE equ 0x6000                       ; smp.c: AP_TRAMP_PHYS

global ap_tramp_start
global ap_tramp_params
global ap_tramp_end
global smp_ipi_stub
global smp_spurious_stub
extern g_lapic
extern watchdog_tick
global watchdog_stub

[BITS 16]
ap_tramp_start:
    cli
    cld
    xor ax, ax
    mov ds, ax
    o32 lgdt [AP_BASE + (ap_gdtr - ap_tramp_start)]
    mov eax, cr0
    or al, 1                             ; CR0.PE
    mov cr0, eax
    jmp dword 0x08:(AP_BASE + (ap_pm32 - ap_tramp_start))

[BITS 32]
ap_pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov eax, [AP_BASE + (ap_tramp_params - ap_tramp_start) + 4]     ; CR4
    mov cr4, eax
    mov eax, [AP_BASE + (ap_tramp_params - ap_tramp_start)]         ; CR3
    mov cr3, eax
    mov esp, [AP_BASE + (ap_tramp_params - ap_tramp_start) + 12]    ; yığın
    mov ecx, [AP_BASE + (ap_tramp_params - ap_tramp_start) + 16]    ; C girişi
    mov eax, [AP_BASE + (ap_tramp_params - ap_tramp_start) + 8]     ; CR0 (sayfalama + önbellek açık)
    mov cr0, eax
    jmp .paged
.paged:
    xor ebp, ebp
    push dword 0                         ; geri dönüş adresi yok
    jmp ecx

align 8
ap_gdt:
    dq 0
    dq 0x00CF9A000000FFFF                ; 0x08: kernel kodu
    dq 0x00CF92000000FFFF                ; 0x10: kernel verisi
ap_gdtr:
    dw 23
    dd AP_BASE + (ap_gdt - ap_tramp_start)

align 4
ap_tramp_params:
    dd 0, 0, 0, 0, 0                     ; CR3, CR4, CR0, ESP, giriş
ap_tramp_end:

; "İş var" kesmesi: tek görevi hlt'yi bitirmek. İşi smp_ap_main döngüsü yapar.
; Yalnızca kernel modundaki çekirdeklere gönderilir (segmentler zaten doğru).
smp_ipi_stub:
    push eax
    mov eax, [g_lapic]
    mov dword [eax + 0xB0], 0            ; EOI
    pop eax
    iretd

; Nöbetçi çekirdeğin APIC sayacı (watchdog.c)
watchdog_stub:
    pushad
    cld
    call watchdog_tick
    popad
    iretd

; Sahte APIC kesmesi EOI istemez
smp_spurious_stub:
    iretd
