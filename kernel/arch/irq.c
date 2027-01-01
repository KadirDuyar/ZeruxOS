/* =============================================================================
 * ZeruX OS — Hardware IRQ Dispatcher Implementasyonu
 * File: kernel/arch/irq.c
 * =============================================================================
 *
 * Bu dosya donanım kesmelerini (IRQ 0..15) yakalar, ilgili C sürücüsüne (Timer,
 * Keyboard) yönlendirir ve PIC'e EOI (End of Interrupt) sinyali gönderir.
 * =============================================================================
 */

#include "linux.h"
#include "klog.h"
#include "irq.h"
#include "pic.h"
#include "gdt.h"
#include "idt.h"
#include "serial.h"
#include "random.h"
#include "scheduler.h"
#include "smp.h"
#include "task.h"
#include "ports.h"
#include "timer.h"
#include <stddef.h>

/* 16 IRQ hattı için C callback handler dizisi */
static irq_handler_t irq_handlers[16][IRQ_SHARE_MAX];

/* Şu an çalışan işleyici ve hata olursa dönülecek nokta */
static void ** volatile g_irq_recover = NULL;
static volatile int     g_irq_line, g_irq_slot;
static int              g_timer_faults = 0;

/* Hattı seviye tetiklemeli PCI aygıtıyla paylaşan diğer sürücü çalışmaya devam etsin */
static void irq_ignore(registers_t *regs) { (void)regs; }

/* Susturulmayan aygıt paylaşılan hattı sürekli çeker: bir tick içinde bu kadar
 * kesme fırtınadır, hat kapatılır (hattı paylaşan sürücü de durur, sistem yaşar). */
#define IRQ_STORM 500u
static void irq_storm_check(int irq) {
    static uint32_t tick, count;
    uint32_t now = timer_get_ticks();
    if (now != tick) { tick = now; count = 0; }
    if (++count < IRQ_STORM) return;
    count = 0;
    pic_mask_irq((uint8_t)irq);
    serial_printf("IRQ%d: interrupt storm, line disabled\n", irq);
}

/* Dış Assembly IRQ Stub Bildirimleri (irq_asm.asm'den gelir) */
extern void irq_stub_0(void);
extern void irq_stub_1(void);
extern void irq_stub_2(void);
extern void irq_stub_3(void);
extern void irq_stub_4(void);
extern void irq_stub_5(void);
extern void irq_stub_6(void);
extern void irq_stub_7(void);
extern void irq_stub_8(void);
extern void irq_stub_9(void);
extern void irq_stub_10(void);
extern void irq_stub_11(void);
extern void irq_stub_12(void);
extern void irq_stub_13(void);
extern void irq_stub_14(void);
extern void irq_stub_15(void);

typedef void (*irq_stub_t)(void);

static const irq_stub_t irq_stubs[16] = {
    irq_stub_0,  irq_stub_1,  irq_stub_2,  irq_stub_3,
    irq_stub_4,  irq_stub_5,  irq_stub_6,  irq_stub_7,
    irq_stub_8,  irq_stub_9,  irq_stub_10, irq_stub_11,
    irq_stub_12, irq_stub_13, irq_stub_14, irq_stub_15
};

/* =============================================================================
 * irq_init() — PIC Remap & IRQ 0..15 IDT Kapılarını Yükle
 * =============================================================================
 */
void irq_init(void) {
    /* 1. 8259A PIC çiplerini remapping et (Master -> 0x20, Slave -> 0x28) */
    pic_init();

    /* 2. IRQ 0..15 stub'larını IDT Kapılarına (32..47) kaydet */
    for (int i = 0; i < 16; i++) {
        idt_set_gate((uint8_t)(32 + i), (uintptr_t)irq_stubs[i], GDT_KERNEL_CODE_SEL, IDT_FLAGS_KERNEL_INT);
    }
}

/* =============================================================================
 * irq_install_handler() — Donanım Sürücüsü Callback Kaydı
 * =============================================================================
 * Sürücü (örn: Timer veya Keyboard) bu fonksiyon ile kendi handler'ını kaydeder.
 * PCI aygıtları aynı hattı paylaşabilir: her hatta IRQ_SHARE_MAX sürücü kaydolur ve
 * kesmede hepsi çağrılır; her sürücü kendi aygıtının durumuna bakıp karar verir.
 * Kayıt sonrasında ilgili IRQ'nun PIC üzerindeki maskesi otomatik kaldırılır (unmask).
 */
void irq_install_handler(uint8_t irq, irq_handler_t handler) {
    if (irq >= 16 || !handler) return;
    for (int k = 0; k < IRQ_SHARE_MAX; k++) {
        if (irq_handlers[irq][k] == handler) return;          /* zaten kayıtlı */
        if (irq_handlers[irq][k]) continue;
        irq_handlers[irq][k] = handler;
        pic_unmask_irq(irq);   /* Sürücü hazır -> IRQ hattını aç */
        kdbg("irq", "IRQ%u handler %d installed", irq, k + 1);
        return;
    }
    kerr("irq", "IRQ%u is shared by too many drivers", irq);
}

/* Görev değişebilir. Program kodundayken kesilen görev buradan başka bir çekirdekte de dönebilir */
static void irq_leave(int user) {
    task_t *t = task_get_current();
    if (t && user) t->in_user = 1;
    if (!irq_in_handler()) scheduler_irq_exit();
    if (t && user) t->in_user = 0;
}

/* =============================================================================
 * irq_handler() — Ana C IRQ Dispatcher
 * =============================================================================
 * Assembly stub'tan çağrılır. İlgili IRQ callback'ini çalıştırır ve PIC'e EOI gönderir.
 */
void irq_handler(registers_t *regs) {
    if (!regs) return;
    int user = regs_from_user(regs);
    if (regs->int_no == VEC_IPI) {
        smp_ipi(user);
        if (smp_cpu_index() != 0) return;
        irq_leave(user);
        if (ARCH_LINUX && user && smp_cpu_index() == 0) linux_signal_return(regs, LINUX_NO_CALL);
        return;
    }

    uint8_t irq = (uint8_t)(regs->int_no - 32);

    /* 1. PIC'e End-of-Interrupt (EOI) sinyalini ÖNCE gönder.
     * Context switch yapıldığında `arch_switch` yığını değiştireceği için bu satıra tekrar dönmeyebilir.
     * EOI önceden gönderilmeli ki 8259A PIC kilitlenmesin!
     */
    pic_send_eoi(irq);
    random_irq(irq);

    /* 2. Kayıtlı sürücü handler'larını çalıştır. İşleyici içinde hata olursa
     * isr_handler() buraya döner: suçlu, kesilen görev değil işleyicidir. */
    if (irq < 16) {
        void *saved[5];
        for (volatile int k = 0; k < IRQ_SHARE_MAX && irq_handlers[irq][k]; k++) {
            if (__builtin_setjmp(saved) == 0) {
                g_irq_recover = saved;
                g_irq_line = irq;
                g_irq_slot = k;
                irq_handlers[irq][k](regs);
                if (irq_handlers[irq][k] == irq_ignore) irq_storm_check((int)irq);
            }
            g_irq_recover = NULL;
        }
    }

    irq_leave(user);
    if (ARCH_LINUX && user && smp_cpu_index() == 0) linux_signal_return(regs, LINUX_NO_CALL);
}

int irq_in_handler(void) { return g_irq_recover != NULL; }

__attribute__((noinline)) void irq_recover_from_fault(void) {
    void **to = g_irq_recover;
    if (!to) return;
    if (g_irq_line == IRQ0_TIMER) {
        /* Zamanlayıcı olmadan sistem yaşamaz: birkaç hataya katlan, sonra panic */
        if (++g_timer_faults > 3) return;
        serial_printf("  -> fault in the timer handler skipped (%d/3)\n\n", g_timer_faults);
    } else {
        irq_handlers[g_irq_line][g_irq_slot] = irq_ignore;
        int left = 0;
        for (int k = 0; k < IRQ_SHARE_MAX && irq_handlers[g_irq_line][k]; k++)
            if (irq_handlers[g_irq_line][k] != irq_ignore) left++;
        /* Aygıtı susturacak kimse kalmadı: hat açık kalırsa kesme fırtınası olur */
        if (!left) pic_mask_irq((uint8_t)g_irq_line);
        serial_printf("  -> IRQ%d handler disabled, the system keeps running.\n\n", g_irq_line);
    }
    g_irq_recover = NULL;
    __builtin_longjmp(to, 1);
}

void irq_abandon(void) {
    g_irq_recover = NULL;
    outb(0xA0, 0x0B); if (inb(0xA0)) outb(0xA0, 0x20);   /* hizmette görünen kesmeyi bitir */
    outb(0x20, 0x0B); if (inb(0x20)) outb(0x20, 0x20);
}
