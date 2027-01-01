/* =============================================================================
 * ZeruX OS — CPU Exception & Kernel Panic Handler
 * File: kernel/arch/isr.c
 * =============================================================================
 *
 * Bir işlemci hatasından sonra kimin sonlanacağına karar verir, raporu yazar.
 * Hataların girişi ve yazmaç dökümü: kernel/arch/<mimari>/fault.c
 * =============================================================================
 */

#include "hda.h"
#include "isr.h"
#include "serial.h"
#include "vga.h"
#include "cpu.h"
#include "keyboard.h"
#include "task.h"
#include "events.h"
#include "watchdog.h"
#include "panic.h"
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

#include "klog.h"
#include "timer.h"
#include "vbe.h"
#include "selftest.h"
#include "smp.h"
#include "irq.h"
#include "fpu.h"
#include "filemap.h"
#include "vmm.h"
#include "ports.h"
#include "boot_cfg.h"

/* Çerçeve zinciri üzerinden çağrı yığını (kernel -fno-omit-frame-pointer ile derlenir).
 * Yalnızca hata anındaki yığın bölgesi içinde kalan çerçeveler izlenir. */
static int collect_backtrace(const registers_t *regs, uintptr_t *out, int max) {
    int n = 0;
    if (regs_from_user(regs)) return 0;            /* kullanıcı yığınına güvenme */
    uintptr_t lo = regs_kernel_sp(regs), hi = lo + TASK_STACK_SIZE;
    /* Yığının üstündeki koruma alanı okunursa rapor yazılırken ikinci hata olurdu */
    uintptr_t top = (lo - KSTACK_BASE) / KSTACK_SLOT * KSTACK_SLOT + KSTACK_BASE + KSTACK_SLOT;
    if (lo >= KSTACK_BASE && lo < KSTACK_END && hi > top) hi = top;
    uintptr_t fp = regs_fp(regs);
    while (n < max && fp >= lo && fp + 2 * sizeof(uintptr_t) <= hi && fp % sizeof(uintptr_t) == 0) {
        uintptr_t next = ((uintptr_t *)fp)[0];
        uintptr_t ret  = ((uintptr_t *)fp)[1];
        if (ret == 0) break;
        out[n++] = ret;
        if (next <= fp) break;
        fp = next;
    }
    return n;
}

/* Hata raporu: UART'a tek blok halinde yazılır (log seviyesinden bağımsız) */
void isr_report(const char *kind, const char *reason, const registers_t *regs, const task_t *t) {
    uint32_t ms = timer_get_uptime_ms();
    serial_printf("\n[t=%u ms] *** %s: %s ***\n", ms, kind, reason);
    if (t) {
        serial_printf("  task   : pid=%u '%s' (%s%s)\n", t->pid, t->name,
                      t->is_user ? "user" : "kernel", t->critical ? ", critical" : "");
    }
    serial_printf("  ip     : %p  err=0x%x\n", (void *)regs_ip(regs), regs->err_code);
    if (regs->int_no == 14) {
        uintptr_t cr2 = cpu_read_cr2();
        serial_printf("  addr   : %p (%s, %s, %s)\n", (void *)cr2,
                      (regs->err_code & 1) ? "protection" : "not-present",
                      (regs->err_code & 16) ? "execute" : (regs->err_code & 2) ? "write" : "read",
                      (regs->err_code & 4) ? "user" : "kernel");
    }
    arch_print_regs(regs);
    const vm_region_t *at = t && regs_from_user(regs) ? vmm_region_at(&t->proc->regions, regs_ip(regs)) : NULL;
    if (at && at->file) serial_printf("  file   : %s + 0x%x\n", filemap_name(at->file), (uint32_t)(at->offset + (regs_ip(regs) - at->start)));

    uintptr_t bt[12];
    int n = collect_backtrace(regs, bt, 12);
    if (n > 0) {
        serial_printf("  stack  :");
        for (int i = 0; i < n; i++) serial_printf(" %p", (void *)bt[i]);
        serial_printf("\n  (to resolve the addresses: addr2line -e build/kernel.elf <adres>)\n");
    }
}

/* =============================================================================
 * kernel_panic() — Kurtarılamaz hata: raporla ve dur
 * =============================================================================
 */
void kernel_panic(const char *reason, registers_t *regs) {
    static int s_depth;
    cpu_cli();
    watchdog_stop();
    if (s_depth++) {                         /* raporu ya da ekranı hazırlarken yeni hata: ilk rapor zaten yazıldı */
        if (boot_cfg_int("panic_reboot", 0) > 0) outb(0x64, 0xFE);
        for (;;) cpu_hlt();
    }
    task_t *t = task_get_current();
    if (!reason) reason = "Unknown";

    if (regs) {
        isr_report("KERNEL PANIC", reason, regs, t);
    } else {
        serial_printf("\n*** KERNEL PANIC: %s ***\n", reason);
        if (t) serial_printf("  task   : pid=%u '%s'\n", t->pid, t->name);
    }
    serial_printf("  System halted.\n");
    hda_pcm_stop();                /* yoksa halkadaki son 170 ms sonsuza dek yinelenir */
    selftest_on_panic();   /* test modunda QEMU'yu hata koduyla kapatır, aksi halde etkisiz */

    panic_show(reason, regs, t, regs && regs->int_no == 14 ? cpu_read_cr2() : 0);        /* dönmez */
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
#include "linux.h"

void isr_handler(registers_t *regs) {
    if (!regs) return;

    const char *reason = "Unknown Exception";
    if (regs->int_no < 32 && exception_names[regs->int_no]) {
        reason = exception_names[regs->int_no];
    }

    /* Öteki çekirdekteki programın hatası ilk çekirdekte ele alınır; kernel kodundaki hata çekirdeği durdurur */
    int cpu = smp_cpu_index();
    if (cpu != 0 && regs_from_user(regs)) {
        smp_go_home(0);
        cpu = 0;
    }
    if (cpu != 0) {
        isr_report("CPU fault", reason, regs, NULL);
        serial_printf("  -> CPU %d halted, the system keeps running.\n\n", cpu);
        smp_halt_self();
    }

    if (regs->int_no == 7 && fpu_handle_nm()) return;
    if (regs->int_no == 2 && watchdog_nmi(&reason)) return;

    task_t *t = task_get_current();
    int user_mode = regs_from_user(regs);
    uintptr_t fault_at = cpu_read_cr2();                 /* dosya sayfası beklenirken başkasının hatası bunu değiştirir */

    /* Programa söz verilmiş sayfaya ilk dokunuş; syscall yürüten kernel de dokunabilir */
    if (regs->int_no == 14 && !(regs->err_code & 1) && t && t->is_user && !irq_in_handler()) {
        uint32_t page;
        vmm_page(t->page_directory, fault_at, &page);
        if ((page & (VMM_FLAG_PRESENT | VMM_FLAG_USER)) == (VMM_FLAG_PRESENT | VMM_FLAG_USER)) return;   /* bu arada başka bir thread getirdi */
        int r = ARCH_LINUX && (page & VMM_FLAG_FILE) ? filemap_fault(t->page_directory, fault_at) : vmm_fault_in(t->page_directory, fault_at);
        if (r > 0) return;
        if (r == -2) { regs->int_no = 17; reason = "Mapped file ends here or cannot be read"; }      /* SIGBUS */
        else if (r < 0) reason = "Out of memory";
        else if (fault_at < USER_STACK_LIMIT && fault_at >= USER_HEAP_LIMIT) reason = "Stack Overflow";
    }

    /* fork'tan beri ortak olan sayfaya ilk yazış: program da onun adına kernel de yazabilir */
    if (ARCH_LINUX && regs->int_no == 14 && (regs->err_code & 3) == 3 && t && t->is_user && !irq_in_handler()) {
        int r = vmm_unshare(t->page_directory, fault_at);
        if (r > 0) return;
        if (r < 0) reason = "Out of memory";
    }
    if (ARCH_LINUX && user_mode && t && linux_signal_fault(regs, fault_at)) return;

    if (irq_in_handler()) {
        isr_report("kernel oops (interrupt handler)", reason, regs, t);
        irq_recover_from_fault();        /* kurtarabildiyse dönmez */
        kernel_panic(reason, regs);
    }

    if (regs->int_no == 8 || regs->int_no == 18 || !t || t->pid == 0) kernel_panic(reason, regs);

    if (!user_mode && t->critical) {
        if (!t->recover || ++t->oops_count > 8) kernel_panic(reason, regs);
        isr_report("kernel oops", reason, regs, t);
        serial_printf("  -> critical task '%s' continues from its recovery point.\n\n", t->name);
        fat32_release_locks_of(t);
        __builtin_longjmp(t->recover, 1);
    }

    int nested = user_mode ? 0 : t->oops_count++;
    if (nested > 1) kernel_panic(reason, regs);

    isr_report(user_mode ? "process fault" : "kernel oops", reason, regs, t);
    serial_printf("  -> '%s' (pid %u) was ended%s, the system keeps running.\n\n", t->name, t->pid,
                  nested ? " (cleanup failed too: its resources were not released)" : "");
    fat32_release_locks_of(t);   /* ölen görev dosya sistemi kilidini tutuyor olabilir */
    kevent_num("proc", "crash", t->name, t->pid);
    if (nested) task_exit_raw();
    task_exit(ARCH_LINUX && t->proc->linux_abi ? -linux_fault_signal(regs->int_no) : -1);      /* geri dönmez */
}
