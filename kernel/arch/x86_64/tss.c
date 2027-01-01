/* =============================================================================
 * ZeruX OS — TSS (x86_64)
 * File: kernel/arch/x86_64/tss.c
 * ============================================================================= */
#include "tss.h"
#include "gdt.h"
#include "smp.h"

typedef struct {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;                         /* yapının sonu: giriş/çıkış izni yok */
} __attribute__((packed)) tss_t;
_Static_assert(sizeof(tss_t) == 104, "TSS boyu");

static tss_t   g_tss[SMP_MAX_CPUS];
static uint8_t g_df_stack[8192] __attribute__((aligned(16)));
static uint8_t g_ap_df_stack[SMP_MAX_CPUS][2048] __attribute__((aligned(16)));

static uint8_t g_nmi_stack[SMP_MAX_CPUS][512] __attribute__((aligned(16)));

/* syscall komutunun kapısı (entry_asm.asm: linux_entry bu sırayı bilir) */
typedef struct { uint64_t kernel_sp, user_sp; } gate_t;
static gate_t g_gate[SMP_MAX_CPUS];
extern void linux_entry(void);

#define MSR_EFER           0xC0000080u
#define MSR_STAR           0xC0000081u
#define MSR_LSTAR          0xC0000082u
#define MSR_SFMASK         0xC0000084u
#define MSR_KERNEL_GS_BASE 0xC0000102u
#define SFMASK             0x47700u              /* AC, NT, IOPL, DF, IF, TF: kernel bunlar kapalı başlar */

static void wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static void gate_init(int cpu) {
    uint32_t lo, hi;
    wrmsr(MSR_STAR, (uint64_t)GDT_KERNEL_CODE_SEL << 32);          /* SS: CS + 8 */
    wrmsr(MSR_LSTAR, (uintptr_t)linux_entry);
    wrmsr(MSR_SFMASK, SFMASK);
    wrmsr(MSR_KERNEL_GS_BASE, (uintptr_t)&g_gate[cpu]);
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(MSR_EFER));
    wrmsr(MSR_EFER, (uint64_t)hi << 32 | lo | 1u);                 /* SCE: kapı en son açılır */
}

static void load(int cpu) {
    g_tss[cpu].ist[TSS_IST_NMI - 1] = (uintptr_t)g_nmi_stack[cpu] + sizeof(g_nmi_stack[cpu]);
    g_tss[cpu].iomap_base = sizeof(tss_t);
    gdt_set_tss(cpu, (uintptr_t)&g_tss[cpu], sizeof(tss_t));
    __asm__ volatile ("ltr %w0" : : "r"(GDT_TSS_FIRST + cpu * 16));
    gate_init(cpu);
}

void tss_init(void) { load(0); }

void tss_set_kernel_stack(int cpu, uintptr_t sp) { g_tss[cpu].rsp[0] = g_gate[cpu].kernel_sp = sp; }

void tss_init_double_fault(uintptr_t cr3) {
    (void)cr3;                                   /* kapı sayfa tablosunu değiştirmez */
    g_tss[0].ist[TSS_IST_DOUBLE_FAULT - 1] = (uintptr_t)g_df_stack + sizeof(g_df_stack);
}

void tss_load_ap(int cpu) {
    if (cpu <= 0 || cpu >= SMP_MAX_CPUS) return;
    g_tss[cpu].ist[TSS_IST_DOUBLE_FAULT - 1] = (uintptr_t)g_ap_df_stack[cpu] + sizeof(g_ap_df_stack[cpu]);
    load(cpu);
}
