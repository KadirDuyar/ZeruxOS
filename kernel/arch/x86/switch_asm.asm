; =============================================================================
; ZeruX OS — Görev geçişi
; File: kernel/arch/x86/switch_asm.asm
; =============================================================================
; void arch_switch(uintptr_t *save_sp, uintptr_t next_sp)
; Yığındaki sıra context.c'deki frame_t ile aynıdır.
; =============================================================================

[BITS 32]

global arch_switch

arch_switch:
    pushfd
    pushad                      ; 4 + 32 bayt: parametreler [esp + 40] ve [esp + 44]
    mov eax, [esp + 40]
    mov edx, [esp + 44]
    mov [eax], esp
    mov esp, edx
    popad
    popfd
    ret                         ; yeni görevin kaldığı yer
