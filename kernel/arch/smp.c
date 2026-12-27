/* =============================================================================
 * ZeruX OS — Çok çekirdek: çekirdekleri uyandırma ve onlara iş verme
 * File: kernel/arch/smp.c
 * =============================================================================
 * Kesmeler bu aşamada 8259 PIC üzerinden yalnızca ilk çekirdeğe gelir; APIC sadece
 * çekirdekler arası kesme (IPI) için kullanılır.
 * cfg/boot.cfg içinde "smp=0" diğer çekirdekleri uyutur (sorun ararken).
 */
#include "smp.h"
#include "tss.h"
#include "acpi.h"
#include "boot_cfg.h"
#include "cpu.h"
#include "gdt.h"
#include "idt.h"
#include "kheap.h"
#include "klog.h"
#include "ports.h"
#include "timer.h"
#include "vmm.h"
#include <stddef.h>

#define AP_TRAMP_PHYS   0x6000u          /* smp_asm.asm: AP_BASE; SIPI vektörü = adres >> 12 */
#define AP_STACK_SIZE   8192u

#define LAPIC_ID        0x020u
#define LAPIC_SVR       0x0F0u
#define LAPIC_ICR_LO    0x300u
#define LAPIC_ICR_HI    0x310u
#define LAPIC_LINT0     0x350u
#define LAPIC_LINT1     0x360u

#define SVR_ENABLE      0x100u
#define LVT_MASKED      0x10000u
#define LVT_EXTINT      0x700u           /* 8259 PIC kesmeleri bu bacaktan geçer */
#define LVT_NMI         0x400u
#define ICR_FIXED       0x4000u
#define ICR_INIT        0x4500u
#define ICR_STARTUP     0x4600u
#define ICR_PENDING     0x1000u

#define VEC_IPI         0xF0u
#define VEC_SPURIOUS    0xFFu
#define MSR_APIC_BASE   0x1Bu

extern uint8_t ap_tramp_start[], ap_tramp_params[], ap_tramp_end[];
extern void smp_ipi_stub(void);
extern void smp_spurious_stub(void);

typedef struct {
    uint8_t           apic_id;
    volatile uint32_t online;
    volatile uint32_t busy;              /* smp_call alır, iş bitince çekirdek bırakır */
    void (*volatile   fn)(void *);
    void *volatile    arg;
} cpu_info_t;

volatile uint8_t *g_lapic = NULL;        /* smp_asm.asm de kullanır */
static cpu_info_t g_cpu[SMP_MAX_CPUS];
static int        g_cpu_count = 1;

static uint32_t lapic_read(uint32_t reg)              { return *(volatile uint32_t *)(g_lapic + reg); }
static void     lapic_write(uint32_t reg, uint32_t v) { *(volatile uint32_t *)(g_lapic + reg) = v; }

int smp_cpu_found(void) { return g_cpu_count; }
int smp_is_online(int cpu) { return cpu == 0 || (cpu > 0 && cpu < g_cpu_count && g_cpu[cpu].online); }

int smp_cpu_online(void) {
    int n = 0;
    for (int i = 0; i < g_cpu_count; i++) n += smp_is_online(i);
    return n;
}

int smp_cpu_index(void) {
    if (!g_lapic) return 0;
    uint8_t id = (uint8_t)(lapic_read(LAPIC_ID) >> 24);
    for (int i = 1; i < g_cpu_count; i++) if (g_cpu[i].apic_id == id) return i;
    return 0;
}

/* ── Yerel APIC ─────────────────────────────────────────────────────────── */

static int lapic_map(void) {
    uint32_t a = 1, b, c = 0, d, lo, hi;
    __asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(d & (1u << 9)) || !(d & (1u << 5))) return -1;                /* APIC ve MSR */
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(MSR_APIC_BASE));
    if (!(lo & (1u << 11)) || (lo & (1u << 10)) || hi) return -1;       /* kapalı, x2APIC ya da 4 GB üstü */
    uint32_t phys = lo & 0xFFFFF000u;
    if (phys < VMM_USER_END) return -1;                                 /* birebir haritası çakışırdı */
    if (vmm_map_page(vmm_get_kernel_page_directory(), phys, phys,
                     VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_CACHE_DISABLE) < 0) return -1;
    g_lapic = (volatile uint8_t *)phys;
    return 0;
}

/* İlk çekirdek: BIOS APIC'i genellikle açık bırakır ve PIC kesmeleri LINT0'dan geçer;
 * o ayara dokunulmaz. Kapalıysa açınca LINT0 maskeli gelir: PIC yolunu biz kurarız. */
static void lapic_enable_bsp(void) {
    uint32_t fl = irq_save(), svr = lapic_read(LAPIC_SVR);
    lapic_write(LAPIC_SVR, SVR_ENABLE | VEC_SPURIOUS);
    if (!(svr & SVR_ENABLE)) {
        lapic_write(LAPIC_LINT0, LVT_EXTINT);
        lapic_write(LAPIC_LINT1, LVT_NMI);
    }
    irq_restore(fl);
}

static int lapic_idle(void) {
    for (int i = 0; i < 100000; i++) {
        if (!(lapic_read(LAPIC_ICR_LO) & ICR_PENDING)) return 1;
        cpu_relax();
    }
    return 0;
}

static int send_ipi(uint8_t apic_id, uint32_t cmd) {
    uint32_t fl = irq_save();            /* iki yazmaç tek işlem gibi yazılmalı */
    int ok = lapic_idle();
    if (ok) {
        lapic_write(LAPIC_ICR_HI, (uint32_t)apic_id << 24);
        lapic_write(LAPIC_ICR_LO, cmd);
        ok = lapic_idle();
    }
    irq_restore(fl);
    return ok ? 0 : -1;
}

/* ── Diğer çekirdekler ──────────────────────────────────────────────────── */

void smp_halt_self(void) {
    int me = smp_cpu_index();
    cpu_cli();
    if (me > 0) g_cpu[me].online = 0;
    for (;;) cpu_hlt();
}

/* Trampolinden, kernel sayfa tablosu ve kendi yığınıyla gelinir */
static void smp_ap_main(void) {
    gdt_load_cpu();
    idt_load_cpu();
    vmm_init_cpu();
    lapic_write(LAPIC_SVR, SVR_ENABLE | VEC_SPURIOUS);
    lapic_write(LAPIC_LINT0, LVT_MASKED);                    /* PIC kesmeleri ilk çekirdeğindir */
    lapic_write(LAPIC_LINT1, LVT_MASKED);

    tss_load_ap(smp_cpu_index());
    cpu_info_t *me = &g_cpu[smp_cpu_index()];
    me->online = 1;
    for (;;) {
        cpu_cli();
        void (*fn)(void *) = me->fn;
        if (!fn) {
            /* sti bir komut gecikmeyle açar: denetim ile hlt arasına gelen IPI kaybolmaz */
            __asm__ volatile ("sti; hlt" ::: "memory");
            continue;
        }
        fn(me->arg);
        me->fn = NULL;
        __sync_synchronize();
        me->busy = 0;
    }
}

static void delay_ms(uint32_t ms) {
    uint32_t t = timer_get_uptime_ms();
    while (timer_get_uptime_ms() - t < ms + 10) cpu_relax();  /* saat 10 ms adımlıdır */
}

static int wait_online(int i, uint32_t ms) {
    uint32_t t = timer_get_uptime_ms();
    while (!g_cpu[i].online && timer_get_uptime_ms() - t < ms + 10) cpu_relax();
    return g_cpu[i].online != 0;
}

/* INIT, 10 ms, SIPI, gerekirse ikinci SIPI (Intel SDM 3A, 8.4) */
static int start_cpu(int i) {
    uint8_t *stack = kmalloc(AP_STACK_SIZE);
    if (!stack) return -1;

    uint32_t *param = (uint32_t *)(AP_TRAMP_PHYS + (uint32_t)(ap_tramp_params - ap_tramp_start));
    uint32_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    param[0] = (uint32_t)vmm_get_kernel_page_directory();
    param[1] = cr4;
    param[2] = cpu_read_cr0();
    param[3] = ((uint32_t)stack + AP_STACK_SIZE) & ~15u;
    param[4] = (uint32_t)smp_ap_main;
    __sync_synchronize();

    uint32_t sipi = ICR_STARTUP | (AP_TRAMP_PHYS >> 12);
    if (send_ipi(g_cpu[i].apic_id, ICR_INIT) == 0) {
        delay_ms(10);
        send_ipi(g_cpu[i].apic_id, sipi);
        for (int k = 0; k < 200 && !g_cpu[i].online; k++) io_wait();
        if (!g_cpu[i].online) send_ipi(g_cpu[i].apic_id, sipi);
        if (wait_online(i, 200)) return 0;
    }
    /* Geç uyanıp sıradaki çekirdeğin yığınını kullanmasın: yeniden INIT bekleme durumuna.
     * Yığını bırakılmaz; hâlâ kullanıyor olabilir. */
    send_ipi(g_cpu[i].apic_id, ICR_INIT);
    delay_ms(10);
    g_cpu[i].online = 0;
    return -1;
}

void smp_init(void) {
    uint8_t ids[SMP_MAX_CPUS];
    int n = acpi_find_cpus(ids, SMP_MAX_CPUS);
    if (n <= 1) { kinfo("smp", "single CPU"); return; }
    if (!boot_cfg_int("smp", 1)) { kinfo("smp", "%d CPUs found, others stay off (smp=0)", n); return; }
    if (lapic_map() < 0) { kwarn("smp", "%d CPUs found but the local APIC is not usable", n); return; }

    idt_set_gate(VEC_IPI, (uint32_t)smp_ipi_stub, GDT_KERNEL_CODE_SEL, IDT_FLAGS_KERNEL_INT);
    idt_set_gate(VEC_SPURIOUS, (uint32_t)smp_spurious_stub, GDT_KERNEL_CODE_SEL, IDT_FLAGS_KERNEL_INT);
    lapic_enable_bsp();

    g_cpu[0].apic_id = (uint8_t)(lapic_read(LAPIC_ID) >> 24);
    g_cpu[0].online  = 1;
    int count = 1;
    for (int i = 0; i < n && count < SMP_MAX_CPUS; i++)
        if (ids[i] != g_cpu[0].apic_id) g_cpu[count++].apic_id = ids[i];
    g_cpu_count = count;

    volatile uint8_t *dst = (volatile uint8_t *)AP_TRAMP_PHYS;
    for (uint32_t i = 0; i < (uint32_t)(ap_tramp_end - ap_tramp_start); i++) dst[i] = ap_tramp_start[i];

    for (int i = 1; i < count; i++)
        if (start_cpu(i) < 0) kwarn("smp", "CPU %d (APIC %u) did not start", i, g_cpu[i].apic_id);
    kinfo("smp", "%d of %d CPUs online", smp_cpu_online(), count);
}

/* ── İş verme ───────────────────────────────────────────────────────────── */

int smp_call(int cpu, void (*fn)(void *), void *arg) {
    if (cpu <= 0 || !fn || !smp_is_online(cpu)) return -1;
    cpu_info_t *c = &g_cpu[cpu];
    if (__sync_lock_test_and_set(&c->busy, 1u)) return -1;
    c->arg = arg;
    __sync_synchronize();
    c->fn = fn;
    send_ipi(c->apic_id, ICR_FIXED | VEC_IPI);
    return 0;
}

int smp_wait(int cpu, uint32_t timeout_ms) {
    if (cpu <= 0 || cpu >= g_cpu_count) return -1;
    uint32_t t = timer_get_uptime_ms();
    while (g_cpu[cpu].busy) {
        if (timer_get_uptime_ms() - t > timeout_ms) return -1;
        cpu_relax();
    }
    return 0;
}
