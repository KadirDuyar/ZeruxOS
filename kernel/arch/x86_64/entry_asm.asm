; =============================================================================
; ZeruX OS — Kesme girişleri, görev geçişi, halka 3'e iniş (x86_64)
; File: kernel/arch/x86_64/entry_asm.asm
; =============================================================================
; Yığındaki sıra arch.h'deki registers_t ile aynıdır. İşlemci girişte yığını 16
; bayta hizalar; 5 + 2 + 15 sözcük sonunda C çağrısı da hizalı olur.
; =============================================================================
[BITS 64]
default rel
section .text

extern isr_handler
extern irq_handler
extern syscall_handler_c
extern double_fault_handler

; %1: C işlevi, void f(registers_t *)
%macro COMMON 1
    push rax
    push rbx
    push rcx
    push rdx
    push rbp
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    cld                                 ; kullanıcı DF=1 bırakmış olabilir; C kodu DF=0 varsayar
    mov rdi, rsp
    call %1
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16                         ; vektör ve hata kodu
    iretq
%endmacro

isr_common:   COMMON isr_handler
irq_common:   COMMON irq_handler
fault_common: COMMON double_fault_handler

; ── İşlemci hataları 0-31. Hata kodunu işlemci koyanlar: 8, 10-14, 17 ───────
%assign i 0
%rep 32
isr_%[i]:
  %if !(i == 8 || (i >= 10 && i <= 14) || i == 17)
    push 0
  %endif
    push i
  %if i == 8
    jmp fault_common
  %else
    jmp isr_common
  %endif
  %assign i i + 1
%endrep

; ── Donanım kesmeleri 0-15 (vektör 32-47) ──────────────────────────────────
%assign i 0
%rep 16
global irq_stub_%[i]
irq_stub_%[i]:
    push 0
    push i + 32
    jmp irq_common
  %assign i i + 1
%endrep

; ── Çekirdekler arası kesme (smp.h: VEC_IPI) ───────────────────────────────
global smp_ipi_stub
smp_ipi_stub:
    push 0
    push 0xF0
    jmp irq_common

; ── int 0x80 ───────────────────────────────────────────────────────────────
global syscall_stub
syscall_stub:
    push 0
    push 0x80
    COMMON syscall_handler_c

; ── void arch_switch(uintptr_t *save_sp, uintptr_t next_sp): context.c frame_t ──
global arch_switch
arch_switch:
    pushfq
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    popfq
    ret                                 ; yeni görevin kaldığı yer

; ── Halka 3'e ilk iniş: yığında iretq çerçevesi hazır, kernel değerleri sızmasın ──
global enter_usermode_asm
enter_usermode_asm:
    cli
    mov eax, 0x23
    mov ds, ax
    mov es, ax
    xor eax, eax                        ; FS'e dokunulmaz: tabanı (TLS) görev geçişinde yazıldı
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    xor r8d, r8d
    xor r9d, r9d
    xor r10d, r10d
    xor r11d, r11d
    xor r12d, r12d
    xor r13d, r13d
    xor r14d, r14d
    xor r15d, r15d
    iretq

; ── Derleyici yapı kopyalarında bunları kendiliğinden çağırır ───────────────
global memcpy
memcpy:
    mov rax, rdi
    mov rcx, rdx
    rep movsb
    ret

global memset
memset:
    mov r8, rdi
    mov eax, esi
    mov rcx, rdx
    rep stosb
    mov rax, r8
    ret

section .rodata
align 8
global isr_stub_table
isr_stub_table:
%assign i 0
%rep 32
    dq isr_%[i]
  %assign i i + 1
%endrep
