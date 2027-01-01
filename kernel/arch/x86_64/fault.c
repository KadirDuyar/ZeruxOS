/* =============================================================================
 * ZeruX OS — İşlemci hatalarının girişi, yazmaç dökümü ve çift hata (x86_64)
 * File: kernel/arch/x86_64/fault.c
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

extern const uintptr_t isr_stub_table[32];           /* entry_asm.asm */

void isr_init(void) {
    for (int i = 0; i < 32; i++) idt_set_gate((uint8_t)i, isr_stub_table[i], GDT_KERNEL_CODE_SEL, IDT_FLAGS_KERNEL_INT);
    idt_set_ist(8, TSS_IST_DOUBLE_FAULT);
    idt_set_ist(2, TSS_IST_NMI);
}

void arch_print_regs(const registers_t *r) {
    serial_printf("  regs   : rax=%p rbx=%p rcx=%p rdx=%p\n", (void *)r->rax, (void *)r->rbx, (void *)r->rcx, (void *)r->rdx);
    serial_printf("           rsi=%p rdi=%p rbp=%p rsp=%p\n", (void *)r->rsi, (void *)r->rdi, (void *)r->rbp, (void *)r->rsp);
    serial_printf("           r8=%p r9=%p r10=%p r11=%p\n", (void *)r->r8, (void *)r->r9, (void *)r->r10, (void *)r->r11);
    serial_printf("           r12=%p r13=%p r14=%p r15=%p\n", (void *)r->r12, (void *)r->r13, (void *)r->r14, (void *)r->r15);
    serial_printf("           cs=0x%x rflags=0x%x\n", (uint32_t)r->cs, (uint32_t)r->rflags);
}

/* Yığını taşan görev kendi yığınının BAŞINA alınıp bitirilir; başka her durumda panic */
static void stack_overflow_exit(void) {
    task_t *t = task_get_current();
    irq_abandon();
    fat32_release_locks_of(t);
    t->oops_count++;
    task_exit(-1);
}

/* Ayrı yığında (IST) çalışır; dönünce işlemci r'deki yerden sürer */
void double_fault_handler(registers_t *r) {
    int cpu = smp_cpu_index();
    if (cpu != 0) {
        serial_printf("\n*** CPU %d: double fault, halted ***\n", cpu);
        smp_halt_self();
    }
    task_t *t = task_get_current();
    uintptr_t cr2 = cpu_read_cr2(), base = t ? (uintptr_t)t->kernel_stack : 0;
    int overflow = t && kstack_is_guard(cr2) && cr2 < base && base - cr2 <= KSTACK_SLOT;
    if (!overflow || t->critical || t->oops_count) kernel_panic(overflow ? "Kernel Stack Overflow" : "Double Fault (#DF)", r);

    isr_report("kernel oops", "Kernel Stack Overflow", r, t);
    serial_printf("  -> '%s' (pid %u) was ended, the system keeps running.\n\n", t->name, t->pid);

    r->rip    = (uintptr_t)stack_overflow_exit;
    r->rsp    = t->kernel_stack_top - 8;             /* işlev girişindeki hizalama */
    r->rbp    = 0;
    r->rflags = 0x2;                                 /* IF kapalı */
    r->cs     = GDT_KERNEL_CODE_SEL;
    r->ss     = GDT_KERNEL_DATA_SEL;
}
