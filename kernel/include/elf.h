/* =============================================================================
 * ZeruX OS — ELF Executable Format Definitions
 * File: kernel/include/elf.h
 * =============================================================================
 */

#ifndef ELF_H
#define ELF_H

#include <stdint.h>
#include "arch.h"

#define ELF_MAGIC 0x464C457F /* 0x7F 'E' 'L' 'F' in Little Endian */

/* e_ident[] indices */
#define EI_MAG0       0
#define EI_MAG1       1
#define EI_MAG2       2
#define EI_MAG3       3
#define EI_CLASS      4
#define EI_DATA       5
#define EI_VERSION    6
#define EI_OSABI      7
#define EI_ABIVERSION 8
#define EI_PAD        9
#define EI_NIDENT    16

/* e_ident[] values */
#define ELFCLASSNONE  0
#define ELFCLASS32    1
#define ELFCLASS64    2

#define ELFDATANONE   0
#define ELFDATA2LSB   1  /* Little Endian */
#define ELFDATA2MSB   2  /* Big Endian */

#define EV_CURRENT    1

/* e_type values */
#define ET_NONE       0
#define ET_REL        1
#define ET_EXEC       2
#define ET_DYN        3
#define ET_CORE       4

/* Kernel yalnızca kendi mimarisinin programlarını yükler: makine numarası ARCH_ELF_MACHINE (arch.h) */
#if __SIZEOF_POINTER__ == 8
#define ELF_CLASS     ELFCLASS64
#else
#define ELF_CLASS     ELFCLASS32
#endif

/* Alan boyları sözcük boyuna göre değişir: iki sınıfta da sıra aynıdır */
typedef struct {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uintptr_t e_entry;
    uintptr_t e_phoff;
    uintptr_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed)) elf_ehdr_t;

/* Program Header Types */
#define PT_NULL       0
#define PT_LOAD       1
#define PT_DYNAMIC    2
#define PT_INTERP     3
#define PT_NOTE       4
#define PT_SHLIB      5
#define PT_PHDR       6

/* Program Header Flags */
#define PF_X          1  /* Executable */
#define PF_W          2  /* Writable */
#define PF_R          4  /* Readable */

/* Program başlığı: p_flags'ın yeri sınıfa göre değişir */
typedef struct {
    uint32_t p_type;
#if __SIZEOF_POINTER__ == 8
    uint32_t p_flags;
#endif
    uintptr_t p_offset;
    uintptr_t p_vaddr;
    uintptr_t p_paddr;
    uintptr_t p_filesz;
    uintptr_t p_memsz;
#if __SIZEOF_POINTER__ != 8
    uint32_t p_flags;
#endif
    uintptr_t p_align;
} __attribute__((packed)) elf_phdr_t;

/* Function Prototypes */
int elf_check_header(const elf_ehdr_t *ehdr);

/* Aşama 1: argv/envp NULL-sonlu dizilerdir. envp == NULL -> ortam miras alınır.
 * user_src = 1 ise diziler çağıran Ring 3 işleminin belleğinden okunur ve doğrulanır. */
int elf_spawn(const char *path, const char *const *argv, const char *const *envp, int user_src);
int elf_execve(const char *path, const char *const *argv, const char *const *envp, int user_src,
                 uintptr_t *out_entry, uintptr_t *out_esp);

/* Kernel thread'inden başlat ve bekleme: işlemi PID 1 toplar. pid | -errno */
int elf_spawn_detached(const char *path, const char *const *argv);

#endif /* ELF_H */
