/* =============================================================================
 * ZeruX OS — Task State Segment (TSS) Driver Implementasyonu
 * File: kernel/arch/x86/tss.c
 * =============================================================================
 *
 * TSS, x86 mimarisinde User Mode (Ring 3) -> Kernel Mode (Ring 0) kesme ve
 * sistem çağrısı geçişlerinde işlemcinin kullanacağı çekirdek stack'ini (esp0)
 * saklayan 104-baytlık donanımsal yapıdır.
 * =============================================================================
 */

#include "klog.h"
#include "tss.h"
#include "gdt.h"
#include "smp.h"
#include "serial.h"

static tss_entry_t g_tss;

/* Assembly LTR (Load Task Register) stub'ı (gdt_asm.asm'de tanımlı) */
extern void tss_flush(void);

/* =============================================================================
 * tss_init() — TSS Yapısını Sıfırla ve GDT'ye Bağlayıp LTR ile Yükle
 * =============================================================================
 */
void tss_init(uint16_t kernel_ss, uint32_t kernel_esp) {
    uint8_t *ptr = (uint8_t*)&g_tss;
    for (uint32_t i = 0; i < sizeof(tss_entry_t); i++) {
        ptr[i] = 0;
    }

    g_tss.ss0        = kernel_ss;   /* 0x10 = Kernel Data Selector */
    g_tss.esp0       = kernel_esp;  /* Çekirdek stack tepesi */
    g_tss.iomap_base = sizeof(tss_entry_t); /* 104 = I/O Bitmap yok */

    /* GDT Index 5 (0x28) içine TSS Descriptor'ını kaydet */
    uint32_t base  = (uint32_t)&g_tss;
    uint32_t limit = sizeof(tss_entry_t) - 1;

    /* Access=0x89 (Present=1, DPL=0, Type=9 -> 32-bit TSS Available) */
    gdt_set_gate(5, base, limit, 0x89, 0x00);

    /* Assembly `ltr` instruction ile Task Register (TR) yazmacına 0x28 yükle */
    tss_flush();

}

/* =============================================================================
 * tss_set_kernel_stack() — Context Switch Esnasında Ring 0 Stack'i Günceller
 * =============================================================================
 * Her görev değişiminde (context switch) çağrılarak TSS.esp0 güncellenir.
 * Böylece Ring 3'te çalışan görev bir kesme aldığında CPU bu stack'e zıplar.
 */
static tss_entry_t g_ap_tss[SMP_MAX_CPUS];

void tss_set_kernel_stack(int cpu, uintptr_t esp0) {
    (cpu ? &g_ap_tss[cpu] : &g_tss)->esp0 = esp0;
}

/* =============================================================================
 * tss_get_tr() — STR (Store Task Register) Komutu ile Donanımsal TR Değerini Döner
 * =============================================================================
 */
uint16_t tss_get_tr(void) {
    uint16_t tr_val = 0;
    __asm__ volatile ("str %0" : "=r"(tr_val));
    return tr_val;
}

/* =============================================================================
 * Çift hata (#DF)
 * =============================================================================
 * Yığın taşınca CPU hata çerçevesini de yazamaz. Kapı aynı yığını kullansaydı
 * üçüncü hata makineyi raporsuz sıfırlardı; görev kapısı ayrı yığına geçer.
 */
static tss_entry_t g_df_tss;
static uint8_t     g_df_stack[8192] __attribute__((aligned(16)));

extern void double_fault_entry(void);        /* isr_asm.asm */

tss_entry_t *tss_get_main(void) { return &g_tss; }

void tss_init_double_fault(uintptr_t cr3) {
    g_df_tss.cr3    = cr3;
    g_df_tss.eip    = (uint32_t)double_fault_entry;
    g_df_tss.eflags = 0x2;
    g_df_tss.esp    = (uint32_t)g_df_stack + sizeof(g_df_stack);
    g_df_tss.esp0   = g_df_tss.esp;
    g_df_tss.cs     = GDT_KERNEL_CODE_SEL;
    g_df_tss.ss0 = g_df_tss.ss = g_df_tss.ds = g_df_tss.es = g_df_tss.fs = g_df_tss.gs = GDT_KERNEL_DATA_SEL;
    g_df_tss.iomap_base = sizeof(tss_entry_t);
    gdt_set_gate(GDT_DF_TSS_SEL / 8, (uint32_t)&g_df_tss, sizeof(tss_entry_t) - 1, 0x89, 0x00);
}

void tss_load_ap(int cpu) {
    if (cpu <= 0 || cpu >= SMP_MAX_CPUS) return;
    g_ap_tss[cpu].ss0 = GDT_KERNEL_DATA_SEL;
    g_ap_tss[cpu].iomap_base = sizeof(tss_entry_t);
    gdt_set_gate_on(cpu, GDT_TSS_SEL / 8, (uint32_t)&g_ap_tss[cpu], sizeof(tss_entry_t) - 1, 0x89, 0x00);
    __asm__ volatile ("ltr %w0" : : "r"(GDT_TSS_SEL));
}
