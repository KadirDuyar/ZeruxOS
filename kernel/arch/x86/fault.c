/* =============================================================================
 * ZeruX OS — İşlemci hatalarının girişi, yazmaç dökümü ve çift hata
 * File: kernel/arch/x86/fault.c
 * =============================================================================
 * Hatadan sonra ne yapılacağına kernel/arch/isr.c karar verir.
 */
#include "isr.h"
#include "cpu.h"
#include "fat32.h"
#include "fpu.h"
#include "gdt.h"
#include "idt.h"
#include "irq.h"
#include "serial.h"
#include "smp.h"
#include "task.h"
#include "tss.h"
#include "vmm.h"

/* =============================================================================
 * Dış Assembly Stub Bildirimleri (isr_asm.asm'de tanımlıdır)
 * =============================================================================
 */
extern void isr_stub_0(void);
extern void isr_stub_1(void);
extern void isr_stub_2(void);
extern void isr_stub_3(void);
extern void isr_stub_4(void);
extern void isr_stub_5(void);
extern void isr_stub_6(void);
extern void isr_stub_7(void);
extern void isr_stub_8(void);
extern void isr_stub_9(void);
extern void isr_stub_10(void);
extern void isr_stub_11(void);
extern void isr_stub_12(void);
extern void isr_stub_13(void);
extern void isr_stub_14(void);
extern void isr_stub_15(void);
extern void isr_stub_16(void);
extern void isr_stub_17(void);
extern void isr_stub_18(void);
extern void isr_stub_19(void);
extern void isr_stub_20(void);
extern void isr_stub_21(void);
extern void isr_stub_22(void);
extern void isr_stub_23(void);
extern void isr_stub_24(void);
extern void isr_stub_25(void);
extern void isr_stub_26(void);
extern void isr_stub_27(void);
extern void isr_stub_28(void);
extern void isr_stub_29(void);
extern void isr_stub_30(void);
extern void isr_stub_31(void);

typedef void (*isr_stub_t)(void);

static const isr_stub_t isr_stubs[32] = {
    isr_stub_0,  isr_stub_1,  isr_stub_2,  isr_stub_3,
    isr_stub_4,  isr_stub_5,  isr_stub_6,  isr_stub_7,
    isr_stub_8,  isr_stub_9,  isr_stub_10, isr_stub_11,
    isr_stub_12, isr_stub_13, isr_stub_14, isr_stub_15,
    isr_stub_16, isr_stub_17, isr_stub_18, isr_stub_19,
    isr_stub_20, isr_stub_21, isr_stub_22, isr_stub_23,
    isr_stub_24, isr_stub_25, isr_stub_26, isr_stub_27,
    isr_stub_28, isr_stub_29, isr_stub_30, isr_stub_31
};

void isr_init(void) {
    for (int i = 0; i < 32; i++) {
        idt_set_gate((uint8_t)i, (uint32_t)isr_stubs[i], GDT_KERNEL_CODE_SEL, IDT_FLAGS_KERNEL_INT);
    }
    idt_set_gate(8, 0, GDT_DF_TSS_SEL, IDT_ATTR_PRESENT | 0x05);   /* görev kapısı */
}

void arch_print_regs(const registers_t *r) {
    serial_printf("  regs   : eax=%x ebx=%x ecx=%x edx=%x cs=0x%x eflags=0x%x\n", r->eax, r->ebx, r->ecx, r->edx, r->cs, r->eflags);
    serial_printf("           esi=%x edi=%x ebp=%x esp=%x\n", r->esi, r->edi, r->ebp, regs_from_user(r) ? r->useresp : r->esp);
}

/* =============================================================================
 * double_fault_handler() — ayrı yığında çalışır (bkz. tss.c)
 * =============================================================================
 * Sıradan nedeni kernel yığınının koruma alanına taşmasıdır. Taşan görev kendi
 * yığınının BAŞINA alınıp bitirilir; başka her durumda panic.
 */
static void stack_overflow_exit(void) {
    __asm__ volatile ("clts");               /* donanımsal görev geçişi TS'yi kurar */
    task_t *t = task_get_current();
    irq_abandon();
    fpu_on_switch(t);
    fat32_release_locks_of(t);
    t->oops_count++;
    task_exit(-1);
}

void double_fault_handler(void) {
    tss_entry_t *m = tss_get_main();
    int cpu = smp_cpu_index();
    if (cpu != 0) {
        serial_printf("\n*** CPU %d: double fault, halted ***\n", cpu);
        smp_halt_self();
    }

    registers_t r;
    uint8_t *z = (uint8_t *)&r;
    for (uint32_t i = 0; i < sizeof(r); i++) z[i] = 0;
    r.int_no = 8;  r.eip = m->eip; r.cs = m->cs;   r.eflags = m->eflags;
    r.eax = m->eax; r.ebx = m->ebx; r.ecx = m->ecx; r.edx = m->edx;
    r.esi = m->esi; r.edi = m->edi; r.ebp = m->ebp; r.esp = m->esp;

    task_t *t = task_get_current();
    uint32_t cr2 = cpu_read_cr2(), base = t ? (uint32_t)t->kernel_stack : 0;
    int overflow = t && kstack_is_guard(cr2) && cr2 < base && base - cr2 <= KSTACK_SLOT;
    if (!overflow || t->critical || t->oops_count) kernel_panic(overflow ? "Kernel Stack Overflow" : "Double Fault (#DF)", &r);

    isr_report("kernel oops", "Kernel Stack Overflow", &r, t);
    serial_printf("  -> '%s' (pid %u) was ended, the system keeps running.\n\n", t->name, t->pid);

    m->eip    = (uint32_t)stack_overflow_exit;
    m->esp    = t->kernel_stack_top - 16;
    m->ebp    = 0;
    m->eflags = 0x2;                          /* IF kapalı */
    m->cs     = GDT_KERNEL_CODE_SEL;
    m->ss = m->ds = m->es = m->fs = m->gs = GDT_KERNEL_DATA_SEL;
    m->cr3    = (uint32_t)t->page_directory;  /* CPU giden bağlamın CR3'ünü kaydetmez */
}
