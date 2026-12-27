ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

SECTIONS {
    /* Kernel'deki VMM_USER_BASE (kernel/include/vmm.h) ile aynı olmalı */
    . = 0x50000000;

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
