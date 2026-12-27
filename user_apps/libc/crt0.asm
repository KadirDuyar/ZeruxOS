[BITS 32]

; =============================================================================
; ZeruX crt0 — işlem giriş noktası
; Kernel yığını şöyle kurar (include/zerux/abi.h):
;   [esp+0] = argc
;   [esp+4] = char **argv  (NULL ile biter)
;   [esp+8] = char **envp  (NULL ile biter)
; envp, libc'nin `environ` değişkenine atanır; main(argc, argv, envp) çağrılır.
; =============================================================================

global _start
extern main
extern exit
extern environ

section .text
_start:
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

.halt:
    jmp .halt
