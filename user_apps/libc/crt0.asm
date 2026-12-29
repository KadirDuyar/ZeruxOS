; =============================================================================
; ZeruX crt0 — işlem giriş noktası
; Kernel yığını şöyle kurar (include/zerux/abi.h):
;   [sp]     = argc
;   [sp+1]   = char **argv  (NULL ile biter)     adımlar sözcük boyundadır:
;   [sp+2]   = char **envp  (NULL ile biter)     32 bitte 4, 64 bitte 8 bayt
; envp, libc'nin `environ` değişkenine atanır; main(argc, argv, envp) çağrılır.
; =============================================================================

global _start
extern main
extern exit
extern environ
extern __tls_setup
extern __thread_main
global __thread_start

section .text
_start:
%ifidn __OUTPUT_FORMAT__, elf64
    mov rbx, rsp
    xor ebp, ebp            ; yığın çerçeve zincirinin sonu
    and rsp, -16
    call __tls_setup
    mov rdi, [rbx]          ; argc
    mov rsi, [rbx + 8]      ; argv
    mov rdx, [rbx + 16]     ; envp
    mov [rel environ], rdx
    call main
    mov edi, eax            ; main'in dönüş değeri = çıkış kodu
    call exit
%else
    call __tls_setup        ; yığın kernel'den 16 bayt hizalı gelmeyebilir, bu işlev aldırmaz
    mov eax, [esp]          ; argc
    mov ebx, [esp + 4]      ; argv
    mov ecx, [esp + 8]      ; envp
    mov [environ], ecx

    xor ebp, ebp            ; yığın çerçeve zincirinin sonu
    and esp, 0xFFFFFFF0     ; 16 bayt hizala
    sub esp, 4              ; 3 argüman (12 bayt) + 4 = 16 -> call anında hizalı
    push ecx                ; envp
    push ebx                ; argv
    push eax                ; argc
    call main

    push eax                ; main'in dönüş değeri = çıkış kodu
    call exit
%endif

.halt:
    jmp .halt

; Yeni thread'in ilk komutu (libc/pthread.c): yığının başında struct pthread adresi durur
__thread_start:
%ifidn __OUTPUT_FORMAT__, elf64
    pop rdi
    call __thread_main
%else
    xor ebp, ebp
    call __thread_main      ; [esp] zaten parametredir
%endif
    jmp $
