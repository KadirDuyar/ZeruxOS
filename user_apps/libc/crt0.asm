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

section .text
_start:
%ifidn __OUTPUT_FORMAT__, elf64
    mov rdi, [rsp]          ; argc
    mov rsi, [rsp + 8]      ; argv
    mov rdx, [rsp + 16]     ; envp
    mov [rel environ], rdx
    xor ebp, ebp            ; yığın çerçeve zincirinin sonu
    and rsp, -16
    call main
    mov edi, eax            ; main'in dönüş değeri = çıkış kodu
    call exit
%else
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
