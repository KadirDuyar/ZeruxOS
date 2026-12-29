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

static void load(int cpu) {
    g_tss[cpu].iomap_base = sizeof(tss_t);
    gdt_set_tss(cpu, (uintptr_t)&g_tss[cpu], sizeof(tss_t));
    __asm__ volatile ("ltr %w0" : : "r"(GDT_TSS_FIRST + cpu * 16));
}

void tss_init(void) { load(0); }

void tss_set_kernel_stack(int cpu, uintptr_t sp) { g_tss[cpu].rsp[0] = sp; }

void tss_init_double_fault(uintptr_t cr3) {
    (void)cr3;                                   /* kapı sayfa tablosunu değiştirmez */
    g_tss[0].ist[TSS_IST_DOUBLE_FAULT - 1] = (uintptr_t)g_df_stack + sizeof(g_df_stack);
}

void tss_load_ap(int cpu) {
    if (cpu <= 0 || cpu >= SMP_MAX_CPUS) return;
    g_tss[cpu].ist[TSS_IST_DOUBLE_FAULT - 1] = (uintptr_t)g_ap_df_stack[cpu] + sizeof(g_ap_df_stack[cpu]);
    load(cpu);
}
