/* =============================================================================
 * ZeruX OS — Dynamic GDT (Global Descriptor Table) Implementasyonu
 * File: kernel/arch/x86/gdt.c
 * =============================================================================
 *
 * 6 Kapılı Dinamik GDT:
 *   - Index 0 (0x00): Null Descriptor
 *   - Index 1 (0x08): Kernel Code Segment (Ring 0)
 *   - Index 2 (0x10): Kernel Data Segment (Ring 0)
 *   - Index 3 (0x18): User Code Segment   (Ring 3, Selector 0x1B)
 *   - Index 4 (0x20): User Data Segment   (Ring 3, Selector 0x23)
 *   - Index 5 (0x28): Task State Segment  (TSS Descriptor)
 * =============================================================================
 */

#include "klog.h"
#include "gdt.h"
#include "tss.h"
#include "smp.h"
#include "serial.h"
#include "cpu.h"

/* 6: çift hata TSS'i, 7..: diğer çekirdeklerin TSS'leri */
#define GDT_NUM_ENTRIES (GDT_AP_TSS_FIRST + SMP_MAX_CPUS)

static gdt_entry_t gdt_entries[GDT_NUM_ENTRIES];
static gdt_ptr_t   gdt_ptr;

/* Low-level assembly fırlatma fonksiyonları (gdt_asm.asm'de tanımlı) */
extern void gdt_flush(gdt_ptr_t *ptr);

/* =============================================================================
 * gdt_set_gate() — GDT Kapısı Oluşturur
 * =============================================================================
 */
void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    gdt_entries[num].base_low    = (base & 0xFFFF);
    gdt_entries[num].base_middle = (base >> 16) & 0xFF;
    gdt_entries[num].base_high   = (base >> 24) & 0xFF;

    gdt_entries[num].limit_low   = (limit & 0xFFFF);
    gdt_entries[num].granularity = (limit >> 16) & 0x0F;

    gdt_entries[num].granularity |= gran & 0xF0;
    gdt_entries[num].access      = access;
}

void gdt_load_cpu(void) { gdt_flush(&gdt_ptr); }

/* =============================================================================
 * gdt_init() — Dinamik GDT ve TSS Kurulumunu Gerçekleştirir
 * =============================================================================
 */
void gdt_init(void) {
    gdt_ptr.limit = (sizeof(gdt_entry_t) * GDT_NUM_ENTRIES) - 1;
    gdt_ptr.base  = (uint32_t)&gdt_entries;

    /* 0x00: Null Descriptor */
    gdt_set_gate(0, 0, 0, 0, 0);

    /* 0x08: Kernel Code Segment (Ring 0, Base=0, Limit=4GB, Access=0x9A, Gran=0xCF) */
    gdt_set_gate(1, 0, 0xFFFFF, 0x9A, 0xCF);

    /* 0x10: Kernel Data Segment (Ring 0, Base=0, Limit=4GB, Access=0x92, Gran=0xCF) */
    gdt_set_gate(2, 0, 0xFFFFF, 0x92, 0xCF);

    /* 0x18: User Code Segment (Ring 3, Base=0, Limit=4GB, Access=0xFA, Gran=0xCF) -> RPL=3 -> 0x1B */
    gdt_set_gate(3, 0, 0xFFFFF, 0xFA, 0xCF);

    /* 0x20: User Data Segment (Ring 3, Base=0, Limit=4GB, Access=0xF2, Gran=0xCF) -> RPL=3 -> 0x23 */
    gdt_set_gate(4, 0, 0xFFFFF, 0xF2, 0xCF);

    /* Assembly `lgdt` ile GDT'yi yükle ve CS/DS segmentlerini güncelle */
    gdt_flush(&gdt_ptr);

    /* TSS Yapısını Kur ve GDT Index 5 (0x28)'e bağla */
    uint32_t current_esp;
    __asm__ volatile ("mov %%esp, %0" : "=r"(current_esp));
    tss_init(GDT_KERNEL_DATA_SEL, current_esp);

    /* 3.0.7 Testi: `str ax` ile Task Register Selector'ın 0x28 olduğunu doğrula */
    uint16_t tr_selector = tss_get_tr();
    if (tr_selector == GDT_TSS_SEL) {
        kdbg("cpu", "GDT: 6 descriptors, TSS at 0x28 (esp0=%p)", (void*)current_esp);
    } else {
        kerr("cpu", "TSS not loaded: TR=0x%x (expected 0x28)", tr_selector);
    }
}
