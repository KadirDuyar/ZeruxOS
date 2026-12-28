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

    .data : {
        *(.data)
        *(.data.*)
    }

    .bss : {
        *(.bss)
        *(.bss.*)
        *(COMMON)
    }
}
