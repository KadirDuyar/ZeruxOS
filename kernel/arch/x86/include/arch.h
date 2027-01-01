/* =============================================================================
 * ZeruX OS — Mimari arayüzü (x86, 32 bit)
 * File: kernel/arch/x86/include/arch.h
 * =============================================================================
 * Ortak kernel kodu yazmaç adlarını, yığın çerçevelerini ve tablo biçimlerini
 * bilmez; işlemciye özgü olan her şeyi buradan ister. Her mimari aynı adları
 * kendi kernel/arch/<mimari>/include/ klasöründe tanımlar:
 *   arch.h             : aşağıdakiler
 *   gdt.h, idt.h, tss.h: gdt_init/gdt_load_cpu, idt_init/idt_set_gate/idt_load_cpu,
 *                        tss_set_kernel_stack/tss_init_double_fault/tss_load_ap
 *   paging.c           : vmm.h'de "mimariye özgü" denenler
 */
#ifndef ARCH_H
#define ARCH_H

#include <stdint.h>

#define ARCH_NAME        "IA-32"
#define ARCH_ELF_MACHINE 3                           /* EM_386 */
#define ARCH_TABLE_SPAN  0x400000u                   /* bir sayfa tablosunun haritaladığı alan */
/* Adres düzeni (vmm.h). Heap, yığın ve program aynı 4 GB'ı RAM'in birebir haritasıyla paylaşır: RAM'in ilk 1 GB'ı */
#define ARCH_RAM_LIMIT   0x40000000u
#define ARCH_HEAP_BASE   0x40000000u
#define ARCH_KSTACK_BASE 0x48000000u
#define ARCH_USER_BASE   0x50000000u
#define ARCH_USER_END    0x80000000u
#define ARCH_DIR_SPAN    ARCH_TABLE_SPAN             /* vmm_dir_entry() NULL ise boş olan alan */
#define ARCH_MMAP_BASE   ARCH_USER_BASE              /* mmap: heap ile pencere bölgesi arasında, yukarıdan aşağı */
#define ARCH_MMAP_END    ARCH_USER_END
#define ARCH_MMIO_MIN    0x80000000u                 /* aygıt belleği bunun altında birebir haritalanamaz */

#define ARCH_LINUX       0
#define ARCH_STACK_SIZE  0x4000u                     /* kernel yığını */
#define ARCH_STACK_SLOT  0x8000u                     /* yığın ve altındaki koruma alanı */

/* ── Kesme çerçevesi ────────────────────────────────────────────────────────
 * Assembly girişleri (isr_asm, irq_asm, syscall_asm) yığına bu sırayla koyar.
 * int_no ve err_code her mimaride bulunur; gerisine aşağıdaki işlevlerle erişilir. */
typedef struct {
    uint32_t ds;                                     /* en son push edilen */
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax; /* pusha */
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags;                        /* CPU */
    uint32_t useresp, ss;                            /* CPU, yalnızca Ring 3'ten gelişte */
} registers_t;

#define ARCH_IP_NAME "EIP"

static inline int       regs_from_user(const registers_t *r) { return (r->cs & 3) == 3; }
static inline uintptr_t regs_ip(const registers_t *r)        { return r->eip; }
static inline uintptr_t regs_fp(const registers_t *r)        { return r->ebp; }
static inline uintptr_t regs_kernel_sp(const registers_t *r) { return r->esp; }

void arch_print_regs(const registers_t *r);          /* hata raporunun yazmaç satırları */

/* ── Sistem çağrısı: numara EAX, parametreler EBX, ECX, EDX, sonuç EAX ─────── */
static inline uint32_t  regs_sys_no(const registers_t *r) { return r->eax; }
static inline uintptr_t regs_arg1(const registers_t *r)   { return r->ebx; }
static inline uintptr_t regs_arg2(const registers_t *r)   { return r->ecx; }
static inline uintptr_t regs_arg3(const registers_t *r)   { return r->edx; }
static inline void      regs_set_result(registers_t *r, intptr_t v) { r->eax = (uint32_t)v; }

/* execve: Ring 3'e yeni programın başından, temiz yazmaçlarla dönülür */
static inline void regs_start_program(registers_t *r, uintptr_t entry, uintptr_t user_sp) {
    r->eip = (uint32_t)entry;
    r->useresp = (uint32_t)user_sp;
    r->ebx = r->ecx = r->edx = r->esi = r->edi = r->ebp = 0;
}

/* ── Görev geçişi ───────────────────────────────────────────────────────────
 * Çalışan görevin yazmaçları kendi yığınına, yığın göstergesi *save_sp'ye yazılır;
 * next_sp'deki görev kaldığı yerden sürer (switch_asm.asm). */
void arch_switch(uintptr_t *save_sp, uintptr_t next_sp);

/* Hiç çalışmamış görevin ilk çerçevesi; dönen değer arch_switch'e verilecek next_sp */
uintptr_t arch_thread_frame(uintptr_t stack_top, void (*entry)(void), void (*on_return)(void));
uintptr_t arch_user_frame(uintptr_t stack_top, uintptr_t entry, uintptr_t user_sp);
static inline void arch_set_gs(uintptr_t base) { (void)base; }                /* 32 bitte GS zaten TLS'tir */
void arch_set_tls(uintptr_t base);                   /* gdt.c: Ring 3'ün GS tabanı; Ring 3'e dönüşte yüklenir */

/* ── Sayfa tabloları: sayfa tablosunu gösteren dizin girdisi ────────────── */
typedef uint32_t arch_dir_entry_t;

/* ── x87 durumu ─────────────────────────────────────────────────────────── */
#define ARCH_FPU_SIZE 108
static inline void arch_fpu_save(uint8_t *st)       { __asm__ volatile ("fnsave %0" : "=m"(*(uint8_t (*)[ARCH_FPU_SIZE])st)); }
static inline void arch_fpu_load(const uint8_t *st) { __asm__ volatile ("frstor %0" : : "m"(*(const uint8_t (*)[ARCH_FPU_SIZE])st)); }
static inline void arch_fpu_init(void)              { __asm__ volatile ("fninit"); }

/* ── Diğer çekirdekler ──────────────────────────────────────────────────────
 * Başlangıç kodunu 1 MB altına koyar; çekirdek bu yığınla entry'ye girer.
 * Dönen değer SIPI'nin göstereceği sayfa numarası. */
uint32_t arch_ap_prepare(uintptr_t stack_top, void (*entry)(void));

#endif
