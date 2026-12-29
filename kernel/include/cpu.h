/* =============================================================================
 * ZeruX OS — CPU Primitives & Control Register Interface
 * File: kernel/include/cpu.h
 * =============================================================================
 *
 * Bu dosya x86 CPU'nun doğrudan kontrol mekanizmalarını sarar:
 *   - Execution control (hlt, pause, cli, sti)
 *   - Control register erişimi (CR0, CR2, CR3, CR4)
 *   - MSR (Model Specific Register) erişimi
 *
 * Intel SDM Referans:
 *   Vol.1 Section 6.3 — Halting the Processor (HLT instruction)
 *   Vol.2 HLT / CLI / STI / PAUSE opcodes
 *   Vol.3 Section 2.5 — Control Registers (CR0-CR4)
 * =============================================================================
 */

#ifndef CPU_H
#define CPU_H

#include <stdint.h>

/* =============================================================================
 * CR0 — Control Register 0 Bit Tanımları
 * =============================================================================
 */
#define CR0_PE   (1U << 0)   /* Protection Enable: 1 = Protected Mode aktif    */
#define CR0_MP   (1U << 1)   /* Monitor Coprocessor: FPU için                  */
#define CR0_EM   (1U << 2)   /* Emulation: FPU yoksa exception üret            */
#define CR0_TS   (1U << 3)   /* Task Switched: FPU context switch              */
#define CR0_ET   (1U << 4)   /* Extension Type: 387 uyumluluğu (read-only)     */
#define CR0_NE   (1U << 5)   /* Numeric Error: FPU hata raporlama modu         */
#define CR0_WP   (1U << 16)  /* Write Protect: Ring 0'da read-only sayfaları koru */
#define CR0_AM   (1U << 18)  /* Alignment Mask: EFLAGS.AC ile hizalama kontrol */
#define CR0_NW   (1U << 29)  /* Not Write-through: önbellek write politikası    */
#define CR0_CD   (1U << 30)  /* Cache Disable: L1/L2 önbelleği kapat           */
#define CR0_PG   (1U << 31)  /* Paging: 1 = sanal bellek aktif                 */

/* =============================================================================
 * cpu_read_cr0() — CR0 Control Register'ı oku
 * =============================================================================
 */
static inline uint32_t cpu_read_cr0(void) {
    uintptr_t cr0;
    __asm__ volatile (
        "mov %%cr0, %0"
        : "=r"(cr0)
    );
    return (uint32_t)cr0;
}

static inline void cpu_flush_tlb(void) {
    uintptr_t cr3;
    __asm__ volatile ("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) : : "memory");
}

/* Sayfa hatasının adresi */
static inline uintptr_t cpu_read_cr2(void) {
    uintptr_t cr2;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    return cr2;
}
static inline uint64_t cpu_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
/* 64 bit / 32 bit; sonuç 32 bite sığmalı (a >> 32 < b) */
static inline uint32_t cpu_div64(uint64_t a, uint32_t b) {
    uint32_t q, r;
    __asm__ ("divl %4" : "=a"(q), "=d"(r) : "a"((uint32_t)a), "d"((uint32_t)(a >> 32)), "r"(b) : "cc");
    return q;
}
static inline void cpu_write_cr2(uintptr_t v) { __asm__ volatile ("mov %0, %%cr2" : : "r"(v)); }

/* =============================================================================
 * cpu_halt() — CPU'yu sonsuz döngüde durdur (HLT loop)
 * =============================================================================
 */
static inline void cpu_halt(void) {
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

/* =============================================================================
 * cpu_hlt() — Tek HLT instruction (interrupt bekleme)
 * =============================================================================
 */
static inline void cpu_hlt(void) {
    __asm__ volatile ("hlt");
}

/* =============================================================================
 * cpu_cli() — Interrupt'ları devre dışı bırak (EFLAGS.IF = 0)
 * =============================================================================
 */
static inline void cpu_cli(void) {
    __asm__ volatile ("cli" ::: "memory");
}

/* Kesmeler kapalı süren uzun işte bekleyen kesmelere ve öteki görevlere sıra verir. Yalnızca görev
 * bağlamında, kilit tutmadan: çağıran görev burada bekletilebilir, hatta sonlandırılabilir */
static inline void cpu_irq_window(void) {
    __asm__ volatile ("sti; nop; cli" ::: "memory");
}

/* =============================================================================
 * cpu_sti() — Interrupt'ları etkinleştir (EFLAGS.IF = 1)
 * =============================================================================
 */
static inline void cpu_sti(void) {
    __asm__ volatile ("sti" ::: "memory");
}

/* =============================================================================
 * cpu_relax() — Spin-wait döngüsünde PAUSE çalıştır
 * =============================================================================
 */
static inline void cpu_relax(void) {
    __asm__ volatile ("pause");
}

/* =============================================================================
 * irq_save() / irq_restore() — iç içe kullanılabilen kritik bölge
 * =============================================================================
 * Tek çekirdekte bu, kernel verisini hem kesmelere hem de başka görevlere karşı
 * korur: syscall'lar zaten kesmeler kapalı çalışır, kernel thread'leri ise açık;
 * ortak veriye dokunan thread bu çifti kullanmazsa ortasında kesilebilir.
 * SMP'ye geçerken spinlock'a dönüşecek tek yer burasıdır.
 * Bölge içinde task_sleep_ms()/task_block() çağrılabilir: bayraklar görev başına
 * saklandığından diğer görevler kendi kesme durumlarıyla çalışmaya devam eder.
 */
static inline uint32_t irq_save(void) {
    uintptr_t flags;                     /* pushf işlemcinin sözcük boyunda yazar */
    __asm__ volatile ("pushf; pop %0; cli" : "=r"(flags) :: "memory");
    return (uint32_t)flags;
}

static inline void irq_restore(uint32_t flags) {
    __asm__ volatile ("push %0; popf" :: "r"((uintptr_t)flags) : "memory", "cc");
}

#endif /* CPU_H */
