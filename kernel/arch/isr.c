/* =============================================================================
 * ZeruX OS — CPU Exception & Kernel Panic Handler
 * File: kernel/arch/isr.c
 * =============================================================================
 *
 * Bu dosya 0–31 arası CPU exception'larını yakalar, detaylı register dump alır
 * ve `kernel_panic()` fonksiyonu ile sistemi güvenli şekilde durdurur.
 * =============================================================================
 */

#include "hda.h"
#include "isr.h"
#include "idt.h"
#include "serial.h"
#include "vga.h"
#include "cpu.h"
#include "keyboard.h"
#include "task.h"
#include "events.h"
#include "watchdog.h"
#include "scheduler.h"
#include <stdbool.h>

/* =============================================================================
 * Exception İsim Tablosu (Const-Correctness: Read-Only Data)
 * =============================================================================
 * `static const char * const` -> hem pointer'ların kendisi hem de işaret ettikleri
 * string'ler sabittir (ROM / .rodata segmentinde saklanır).
 */
static const char * const exception_names[32] = {
    [0]  = "Divide-by-Zero Error (#DE)",
    [1]  = "Debug Exception (#DB)",
    [2]  = "Non-Maskable Interrupt (NMI)",
    [3]  = "Breakpoint Exception (#BP)",
    [4]  = "Overflow Exception (#OF)",
    [5]  = "BOUND Range Exceeded (#BR)",
    [6]  = "Invalid Opcode Exception (#UD)",
    [7]  = "Device Not Available (#NM)",
    [8]  = "Double Fault (#DF)",
    [9]  = "Coprocessor Segment Overrun",
    [10] = "Invalid TSS (#TS)",
    [11] = "Segment Not Present (#NP)",
    [12] = "Stack-Segment Fault (#SS)",
    [13] = "General Protection Fault (#GP)",
    [14] = "Page Fault (#PF)",
    [15] = "Reserved Exception",
    [16] = "x87 Floating-Point Exception (#MF)",
    [17] = "Alignment Check Exception (#AC)",
    [18] = "Machine Check Exception (#MC)",
    [19] = "SIMD Floating-Point Exception (#XM)",
    [20] = "Virtualization Exception (#VE)",
    [21] = "Reserved Exception",
    [22] = "Reserved Exception",
    [23] = "Reserved Exception",
    [24] = "Reserved Exception",
    [25] = "Reserved Exception",
    [26] = "Reserved Exception",
    [27] = "Reserved Exception",
    [28] = "Reserved Exception",
    [29] = "Reserved Exception",
    [30] = "Security Exception",
    [31] = "Reserved Exception"
};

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

/* =============================================================================
 * isr_init() — Tüm CPU Exception Kapılarını IDT'ye Kaydet
 * =============================================================================
 */
#include "klog.h"
#include "timer.h"
#include "vbe.h"
#include "selftest.h"
#include "smp.h"
#include "tss.h"
#include "gdt.h"
#include "irq.h"
#include "fpu.h"
#include "vmm.h"
#include "ports.h"
#include "boot_cfg.h"

void isr_init(void) {
    for (int i = 0; i < 32; i++) {
        idt_set_gate((uint8_t)i, (uint32_t)isr_stubs[i], 0x08, IDT_FLAGS_KERNEL_INT);
    }
    idt_set_gate(8, 0, GDT_DF_TSS_SEL, IDT_ATTR_PRESENT | 0x05);   /* görev kapısı */
}

/* ── Küçük biçimlendirme yardımcıları (panik anında heap kullanılmaz) ───── */
static void hex8(char *out, uint32_t v) {
    const char *d = "0123456789abcdef";
    for (int i = 7; i >= 0; i--) { out[i] = d[v & 0xF]; v >>= 4; }
    out[8] = '\0';
}

static int str_append(char *dst, int pos, int cap, const char *src) {
    while (*src && pos < cap - 1) dst[pos++] = *src++;
    dst[pos] = '\0';
    return pos;
}

static int hex_append(char *dst, int pos, int cap, uint32_t v) {
    char h[9];
    hex8(h, v);
    pos = str_append(dst, pos, cap, "0x");
    return str_append(dst, pos, cap, h);
}

static uint32_t read_cr2(void) {
    uint32_t v;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(v));
    return v;
}

/* EBP zinciri üzerinden çağrı yığını (kernel -fno-omit-frame-pointer ile derlenir).
 * Yalnızca hata anındaki yığın bölgesi içinde kalan çerçeveler izlenir. */
static int collect_backtrace(registers_t *regs, uint32_t *out, int max) {
    int n = 0;
    if ((regs->cs & 3) == 3) return 0;           /* kullanıcı yığınına güvenme */
    uint32_t lo = regs->esp, hi = regs->esp + TASK_STACK_SIZE;
    /* Yığının üstündeki koruma alanı okunursa rapor yazılırken ikinci hata olurdu */
    uint32_t top = (lo - KSTACK_BASE) / KSTACK_SLOT * KSTACK_SLOT + KSTACK_BASE + KSTACK_SLOT;
    if (lo >= KSTACK_BASE && lo < KSTACK_END && hi > top) hi = top;
    uint32_t ebp = regs->ebp;
    while (n < max && ebp >= lo && ebp + 8 <= hi && (ebp & 3) == 0) {
        uint32_t next = ((uint32_t *)ebp)[0];
        uint32_t ret  = ((uint32_t *)ebp)[1];
        if (ret == 0) break;
        out[n++] = ret;
        if (next <= ebp) break;
        ebp = next;
    }
    return n;
}

/* Hata raporu: UART'a tek blok halinde yazılır (log seviyesinden bağımsız) */
static void fault_report(const char *kind, const char *reason, registers_t *regs, task_t *t) {
    uint32_t ms = timer_get_uptime_ms();
    serial_printf("\n[t=%u ms] *** %s: %s ***\n", ms, kind, reason);
    if (t) {
        serial_printf("  task   : pid=%u '%s' (%s%s)\n", t->pid, t->name,
                      t->is_user ? "user" : "kernel", t->critical ? ", critical" : "");
    }
    serial_printf("  eip    : %p  cs=0x%x  err=0x%x  eflags=0x%x\n",
                  (void *)regs->eip, regs->cs, regs->err_code, regs->eflags);
    if (regs->int_no == 14) {
        uint32_t cr2 = read_cr2();
        serial_printf("  addr   : %p (%s, %s, %s)\n", (void *)cr2,
                      (regs->err_code & 1) ? "protection" : "not-present",
                      (regs->err_code & 2) ? "write" : "read",
                      (regs->err_code & 4) ? "user" : "kernel");
    }
    serial_printf("  regs   : eax=%x ebx=%x ecx=%x edx=%x\n", regs->eax, regs->ebx, regs->ecx, regs->edx);
    serial_printf("           esi=%x edi=%x ebp=%x esp=%x\n", regs->esi, regs->edi, regs->ebp,
                  ((regs->cs & 3) == 3) ? regs->useresp : regs->esp);

    uint32_t bt[12];
    int n = collect_backtrace(regs, bt, 12);
    if (n > 0) {
        serial_printf("  stack  :");
        for (int i = 0; i < n; i++) serial_printf(" %p", (void *)bt[i]);
        serial_printf("\n  (adresleri cozmek icin: addr2line -e build/kernel.elf <adres>)\n");
    }
}

/* Panik ekranı: VBE etkinse framebuffer'a, değilse VGA metin moduna çizilir */
static void panic_screen(const char *reason, registers_t *regs, task_t *t) {
    char line[96];
    int p;

    if (g_vbe_enabled) {
        uint32_t bg = 0x7A1010, fg = 0xFFFFFF, dim = 0xFFC8C8;
        vbe_fill_rect(0, 0, g_vbe_width, g_vbe_height, bg);
        int x = 48, y = 64;
        vbe_draw_string(x, y, "ZeruX - KERNEL PANIC", 0xFFE066, bg); y += 40;
        vbe_draw_string(x, y, reason ? reason : "Unknown fatal error", fg, bg); y += 32;
        if (t) {
            p = str_append(line, 0, sizeof(line), "Task: ");
            p = str_append(line, p, sizeof(line), t->name);
            p = str_append(line, p, sizeof(line), t->critical ? " (critical)" : "");
            vbe_draw_string(x, y, line, dim, bg); y += 20;
        }
        if (regs) {
            p = str_append(line, 0, sizeof(line), "EIP: ");
            p = hex_append(line, p, sizeof(line), regs->eip);
            p = str_append(line, p, sizeof(line), "   ERR: ");
            p = hex_append(line, p, sizeof(line), regs->err_code);
            if (regs->int_no == 14) {
                p = str_append(line, p, sizeof(line), "   CR2: ");
                p = hex_append(line, p, sizeof(line), read_cr2());
            }
            vbe_draw_string(x, y, line, dim, bg); y += 20;
        }
        y += 24;
        vbe_draw_string(x, y, "Sistem, veri bozulmasini onlemek icin durduruldu.", fg, bg); y += 20;
        vbe_draw_string(x, y, "Ayrintili rapor seri portta (COM1).", fg, bg);
        vbe_refresh_screen();
        return;
    }

    vga_init(COLOR_WHITE, COLOR_RED);
    vga_puts_centered(2, "  ! ! !   K E R N E L   P A N I C   ! ! !  ", vga_attr(COLOR_YELLOW, COLOR_RED));
    vga_puts_centered(4, reason ? reason : "Unknown Fatal Error", vga_attr(COLOR_WHITE, COLOR_RED));
    if (t) vga_puts_centered(6, t->name, vga_attr(COLOR_LIGHT_GREY, COLOR_RED));
    if (regs) {
        p = str_append(line, 0, sizeof(line), "EIP ");
        p = hex_append(line, p, sizeof(line), regs->eip);
        vga_puts_centered(8, line, vga_attr(COLOR_LIGHT_CYAN, COLOR_RED));
    }
    vga_puts_centered(22, "Ayrintili rapor seri portta (COM1).", vga_attr(COLOR_YELLOW, COLOR_RED));
}

/* =============================================================================
 * kernel_panic() — Kurtarılamaz hata: raporla ve dur
 * =============================================================================
 */
void kernel_panic(const char *reason, registers_t *regs) {
    cpu_cli();
    watchdog_stop();
    task_t *t = task_get_current();

    if (regs) {
        fault_report("KERNEL PANIC", reason ? reason : "Unknown", regs, t);
    } else {
        serial_printf("\n*** KERNEL PANIC: %s ***\n", reason ? reason : "Unknown");
        if (t) serial_printf("  task   : pid=%u '%s'\n", t->pid, t->name);
    }
    serial_printf("  Sistem durduruldu.\n");
    hda_pcm_stop();                /* yoksa halkadaki son 170 ms sonsuza dek yinelenir */
    selftest_on_panic();   /* test modunda QEMU'yu hata koduyla kapatır, aksi halde etkisiz */

    panic_screen(reason, regs, t);

    /* BOOT.CFG: panic_reboot=N -> N saniye sonra yeniden başlat (0: bekle) */
    int left = boot_cfg_int("panic_reboot", 0);
    int reboot = left > 0;
    bool led_state = false;
    while (1) {
        keyboard_set_leds(led_state, led_state, led_state);
        led_state = !led_state;
        /* Kesmeler kapalı, sayaç durmuş: saniyeyi RTC'den say (RTC yoksa döngü sınırlı) */
        outb(0x70, 0x80);
        uint8_t sec = inb(0x71);
        for (int i = 0; i < 40000000 && inb(0x71) == sec; i++) { }
        if (reboot && --left <= 0) outb(0x64, 0xFE);  /* 8042: işlemciyi sıfırla */
    }
}

/* =============================================================================
 * isr_handler() — CPU exception politikası
 * =============================================================================
 *  - Ring 3'te hata             : yalnızca o işlem sonlandırılır.
 *  - Ring 0'da, kritik olmayan  : "oops" — hatalı görev (kernel thread'i veya
 *    görevde                       syscall yürüten işlem) sonlandırılır, sistem
 *                                  çalışmaya devam eder (Linux oops modeli).
 *  - Kesme işleyicisinde        : işleyici devre dışı kalır, kesilen görev sürer.
 *  - Oops temizliğinde ikinci hata: görev, kaynakları bırakılmadan bitirilir.
 *  - Kurtarma noktası olan kritik görev (reaper): o noktadan sürer.
 *  - Yığın taşması (çift hata)   : yalnızca taşan görev biter.
 *  - PID 0, makine denetimi, üst üste kurtarılamayan hata: kernel panic.
 */
#include "fat32.h"

void isr_handler(registers_t *regs) {
    if (!regs) return;

    const char *reason = "Unknown Exception";
    if (regs->int_no < 32 && exception_names[regs->int_no]) {
        reason = exception_names[regs->int_no];
    }

    /* Diğer çekirdekler görev çalıştırmaz: hata ilk çekirdekteki görevin suçu değildir */
    int cpu = smp_cpu_index();
    if (cpu != 0) {
        fault_report("CPU fault", reason, regs, NULL);
        serial_printf("  -> CPU %d durduruldu, sistem calismaya devam ediyor.\n\n", cpu);
        smp_halt_self();
    }

    if (regs->int_no == 7 && fpu_handle_nm()) return;
    if (regs->int_no == 2 && watchdog_nmi(&reason)) return;

    task_t *t = task_get_current();
    int user_mode = ((regs->cs & 3) == 3);

    if (irq_in_handler()) {
        fault_report("kernel oops (kesme isleyicisi)", reason, regs, t);
        irq_recover_from_fault();        /* kurtarabildiyse dönmez */
        kernel_panic(reason, regs);
    }

    if (regs->int_no == 8 || regs->int_no == 18 || !t || t->pid == 0) kernel_panic(reason, regs);

    if (!user_mode && t->critical) {
        if (!t->recover || ++t->oops_count > 8) kernel_panic(reason, regs);
        fault_report("kernel oops", reason, regs, t);
        serial_printf("  -> kritik gorev '%s' kurtarma noktasindan suruyor.\n\n", t->name);
        fat32_release_locks_of(t);
        __builtin_longjmp(t->recover, 1);
    }

    int nested = user_mode ? 0 : t->oops_count++;
    if (nested > 1) kernel_panic(reason, regs);

    fault_report(user_mode ? "process fault" : "kernel oops", reason, regs, t);
    serial_printf("  -> '%s' (pid %u) sonlandirildi%s, sistem calismaya devam ediyor.\n\n", t->name, t->pid,
                  nested ? " (temizlik de hata verdi: kaynaklari birakilmadi)" : "");
    fat32_release_locks_of(t);   /* ölen görev dosya sistemi kilidini tutuyor olabilir */
    kevent_num("proc", "crash", t->name, t->pid);
    if (nested) task_exit_raw();
    task_exit(-1);               /* geri dönmez */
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
        serial_printf("\n*** CPU %d: cift hata, durduruldu ***\n", cpu);
        smp_halt_self();
    }

    registers_t r;
    uint8_t *z = (uint8_t *)&r;
    for (uint32_t i = 0; i < sizeof(r); i++) z[i] = 0;
    r.int_no = 8;  r.eip = m->eip; r.cs = m->cs;   r.eflags = m->eflags;
    r.eax = m->eax; r.ebx = m->ebx; r.ecx = m->ecx; r.edx = m->edx;
    r.esi = m->esi; r.edi = m->edi; r.ebp = m->ebp; r.esp = m->esp;

    task_t *t = task_get_current();
    uint32_t cr2 = read_cr2(), base = t ? (uint32_t)t->kernel_stack : 0;
    int overflow = t && kstack_is_guard(cr2) && cr2 < base && base - cr2 <= KSTACK_SLOT;
    if (!overflow || t->critical || t->oops_count) kernel_panic(overflow ? "Kernel Stack Overflow" : "Double Fault (#DF)", &r);

    fault_report("kernel oops", "Kernel Stack Overflow", &r, t);
    serial_printf("  -> '%s' (pid %u) sonlandirildi, sistem calismaya devam ediyor.\n\n", t->name, t->pid);

    m->eip    = (uint32_t)stack_overflow_exit;
    m->esp    = t->kernel_stack_top - 16;
    m->ebp    = 0;
    m->eflags = 0x2;                          /* IF kapalı */
    m->cs     = GDT_KERNEL_CODE_SEL;
    m->ss = m->ds = m->es = m->fs = m->gs = GDT_KERNEL_DATA_SEL;
    m->cr3    = (uint32_t)t->page_directory;  /* CPU giden bağlamın CR3'ünü kaydetmez */
}
