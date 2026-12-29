ENTRY(_start)

SECTIONS {
    /* Kernel'deki ARCH_USER_BASE (kernel/arch/<mimari>/include/arch.h) ile aynı olmalı; 64 bitte Makefile verir */
    . = DEFINED(USER_BASE) ? USER_BASE : 0x50000000;

    .text : {
        *(.text)
        *(.text.*)
    }

    .rodata : {
        *(.rodata)
        *(.rodata.*)
    }

    /* Kod ve sabitler salt okunur yüklenir (kernel/task/elf.c): veri yeni sayfada başlar */
    . = ALIGN(0x1000);

    /* Her thread'e kopyalanan __thread değişkenleri (libc/tls.c) */
    .tdata : ALIGN(64) {
        __tls_start = .;
        *(.tdata .tdata.*)
        *(.tbss .tbss.*)
        . = ALIGN(64);
        __tls_end = .;
    }

    .data : {
        *(.data)
        *(.data.*)
    }

    .bss : ALIGN(64) {
        *(.bss)
        *(.bss.*)
        *(COMMON)
        . = ALIGN(64);
        __tls_main = .;                 /* ilk thread'in kopyası ve struct pthread'i */
        . += SIZEOF(.tdata) + 512;
    }
}
