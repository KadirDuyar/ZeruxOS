/* =============================================================================
 * ZeruX OS — Mimari arayüzü (x86_64)
 * File: kernel/arch/x86_64/include/arch.h
 * =============================================================================
 * Adların anlamı: kernel/arch/x86/include/arch.h
 */
#ifndef ARCH_H
#define ARCH_H

#include <stdint.h>

#define ARCH_NAME        "x86-64"
#define ARCH_ELF_MACHINE 62                          /* EM_X86_64 */
#define ARCH_TABLE_SPAN  0x200000u                   /* bir sayfa tablosu 2 MB haritalar */
/* Adres düzeni (vmm.h): RAM ve aygıtlar en alt 512 GB'ta birebir, programlar ondan sonra,
 * kernel heap'i ve yığınları üst yarıda. Her biri en üst tablonun ayrı girdisindedir. */
#define ARCH_RAM_LIMIT   0x1000000000ull             /* 64 GB: pmm bitmap'i 2 MB'ı geçmesin */
#define ARCH_HEAP_BASE   0xFFFF800000000000ull
#define ARCH_KSTACK_BASE 0xFFFF810000000000ull
#define ARCH_USER_BASE   0x8000000000ull             /* user_apps/Makefile: BASE_x86_64 */
#define ARCH_USER_END    0x80C0000000ull             /* 3 GB */
#define ARCH_DIR_SPAN    0x40000000ull               /* vmm_dir_entry() NULL ise boş olan alan: 1 GB */
#define ARCH_MMAP_BASE   0x10000000000ull            /* 1 TB: program alanından ayrı */
#define ARCH_MMAP_END    0x7FFFFFFFF000ull           /* 47 bitin sonu; son sayfa boş kalır */
#define ARCH_MMIO_MIN    0x100000u

#define ARCH_LINUX       1                           /* Linux programları çalışır (linux.c) */

#define ARCH_STACK_SIZE  0x6000u                     /* çerçeveler 32 bittekinden büyüktür */
#define ARCH_STACK_SLOT  0x10000u

/* ── Kesme çerçevesi (entry_asm.asm bu sırayla koyar) ───────────────────── */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rbp, rdx, rcx, rbx, rax;
    uint32_t int_no, pad0, err_code, pad1;
    uint64_t rip, cs, rflags, rsp, ss;               /* CPU; her gelişte beşi de */
} registers_t;

#define ARCH_IP_NAME "RIP"

static inline int       regs_from_user(const registers_t *r) { return (r->cs & 3) == 3; }
static inline uintptr_t regs_ip(const registers_t *r)        { return r->rip; }
static inline uintptr_t regs_fp(const registers_t *r)        { return r->rbp; }
static inline uintptr_t regs_kernel_sp(const registers_t *r) { return r->rsp; }

void arch_print_regs(const registers_t *r);

/* ── Sistem çağrısı: numara RAX, parametreler RBX, RCX, RDX, sonuç RAX ────── */
static inline uint32_t  regs_sys_no(const registers_t *r) { return (uint32_t)r->rax; }
static inline uintptr_t regs_arg1(const registers_t *r)   { return r->rbx; }
static inline uintptr_t regs_arg2(const registers_t *r)   { return r->rcx; }
static inline uintptr_t regs_arg3(const registers_t *r)   { return r->rdx; }
static inline void      regs_set_result(registers_t *r, intptr_t v) { r->rax = (uint64_t)v; }

static inline void regs_start_program(registers_t *r, uintptr_t entry, uintptr_t user_sp) {
    *r = (registers_t){ .int_no = r->int_no, .rip = entry, .cs = r->cs, .rflags = 0x202, .rsp = user_sp, .ss = r->ss };
}

/* ── Görev geçişi ───────────────────────────────────────────────────────── */
void arch_switch(uintptr_t *save_sp, uintptr_t next_sp);
uintptr_t arch_thread_frame(uintptr_t stack_top, void (*entry)(void), void (*on_return)(void));
uintptr_t arch_fork_frame(uintptr_t stack_top, const registers_t *regs, uintptr_t user_sp);
uintptr_t arch_user_frame(uintptr_t stack_top, uintptr_t entry, uintptr_t user_sp);
/* Ring 3'ün FS tabanı. Program FS'i yeniden yükleyip tabanı silebilir: her geçişte yazılır */
static inline void arch_set_tls(uintptr_t base) {
    __asm__ volatile ("wrmsr" : : "c"(0xC0000100u), "a"((uint32_t)base), "d"((uint32_t)(base >> 32)));
}
/* GS tabanı (yalnızca Linux programları ister). Kernel'in kendi GS'i ayrı yazmaçtadır, bkz. linux_entry.
 * Adres Ring 3'ün alanında olmalı: biçimsiz adresi işlemci hatayla geri çevirir */
static inline void arch_set_gs(uintptr_t base) {
    __asm__ volatile ("wrmsr" : : "c"(0xC0000101u), "a"((uint32_t)base), "d"((uint32_t)(base >> 32)));
}

/* ── Sayfa tabloları: sayfa tablosunu gösteren dizin girdisi ────────────── */
typedef uint64_t arch_dir_entry_t;

/* ── x87 ve SSE durumu ──────────────────────────────────────────────────────
 * fxsave 16 bayt hizalı 512 bayt ister; görev yapısı 8 bayt hizalıdır. */
#define ARCH_FPU_SIZE (512 + 16)
static inline uint8_t *arch_fpu_area(const uint8_t *st) { return (uint8_t *)(((uintptr_t)st + 15) & ~(uintptr_t)15); }
static inline void arch_fpu_save(uint8_t *st)       { __asm__ volatile ("fxsave64 (%0)"  : : "r"(arch_fpu_area(st)) : "memory"); }
static inline void arch_fpu_load(const uint8_t *st) { __asm__ volatile ("fxrstor64 (%0)" : : "r"(arch_fpu_area(st)) : "memory"); }
void arch_fpu_init(void);                            /* önceki görevin SSE yazmaçları da silinir */

/* ── Diğer çekirdekler ──────────────────────────────────────────────────── */
uint32_t arch_ap_prepare(uintptr_t stack_top, void (*entry)(void));

#endif
