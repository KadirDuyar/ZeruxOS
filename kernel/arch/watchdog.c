/* =============================================================================
 * ZeruX OS — Bekçi
 * File: kernel/arch/watchdog.c
 * =============================================================================
 */
#include "watchdog.h"
#include "boot_cfg.h"
#include "cpu.h"
#include "events.h"
#include "gdt.h"
#include "idt.h"
#include "klog.h"
#include "ports.h"
#include "smp.h"
#include "timer.h"
#include <stddef.h>

/* ── 1. Kilitlenme ──────────────────────────────────────────────────────── */

#define LAPIC_ID         0x020u
#define LAPIC_EOI        0x0B0u
#define LAPIC_ICR_LO     0x300u
#define LAPIC_ICR_HI     0x310u
#define LAPIC_LVT_TIMER  0x320u
#define LAPIC_TIMER_INIT 0x380u
#define LAPIC_TIMER_CUR  0x390u
#define LAPIC_TIMER_DIV  0x3E0u
#define LVT_MASKED       0x10000u
#define LVT_PERIODIC     0x20000u
#define ICR_NMI          0x4400u
#define VEC_WATCHDOG     0xF1u
#define CHECKS_PER_SEC   2u

extern void watchdog_stub(void);             /* smp_asm.asm */
static uint32_t rd(uint32_t reg)              { return *(volatile uint32_t *)(g_lapic + reg); }
static void     wr(uint32_t reg, uint32_t v)  { *(volatile uint32_t *)(g_lapic + reg) = v; }

static volatile int      g_on;
static volatile uint32_t g_fired_tick, g_fired;      /* NMI gönderildiğinde saat ve kaçıncı deneme */
static uint32_t          g_limit, g_boss;            /* denetim sayısı; ilk çekirdeğin APIC kimliği */
static int               g_reset;                    /* panic_reboot açık: NMI de sonuçsuzsa sıfırla */

/* watchdog_stub çağırır: yalnızca nöbetçi çekirdekte; program kodunu da kesebilir, yazmaçlardan başka bir şeye dokunmaz */
void watchdog_tick(void) {
    static uint32_t s_tick, s_same;
    uint32_t now = timer_get_ticks();
    wr(LAPIC_EOI, 0);
    if (!g_on || now != s_tick) { s_tick = now; s_same = 0; g_fired = 0; return; }
    if (++s_same < g_limit) return;
    s_same = 0;
    if (g_reset && g_fired >= 3) outb(0x64, 0xFE);
    g_fired_tick = now;
    g_fired++;
    __sync_synchronize();
    wr(LAPIC_ICR_HI, g_boss << 24);
    wr(LAPIC_ICR_LO, ICR_NMI);
}

/* smp_call() ile nöbetçi çekirdekte: APIC sayacının hızı bilinmez, 50 ms ile ölçülür */
static void guard_setup(void *arg) {
    (void)arg;
    wr(LAPIC_LVT_TIMER, LVT_MASKED | VEC_WATCHDOG);
    wr(LAPIC_TIMER_DIV, 0x3);                                /* 16'ya böl */
    uint32_t t = timer_get_ticks(), spin = 0;
    while (timer_get_ticks() == t) if (++spin > 200000000u) return;
    wr(LAPIC_TIMER_INIT, 0xFFFFFFFFu);
    for (t = timer_get_ticks(), spin = 0; timer_get_ticks() - t < 5; ) if (++spin > 1000000000u) return;
    uint32_t per_50ms = 0xFFFFFFFFu - rd(LAPIC_TIMER_CUR);
    if (per_50ms < 100 || per_50ms > 0xFFFFFFFFu / 20) return;
    wr(LAPIC_LVT_TIMER, LVT_PERIODIC | VEC_WATCHDOG);
    wr(LAPIC_TIMER_INIT, per_50ms * (20 / CHECKS_PER_SEC));
    g_on = 1;
}

int watchdog_start(void) {
    int sec = boot_cfg_int("watchdog", 10);
    if (sec <= 0 || sec > 600) return -1;
    if (!g_lapic || !smp_is_online(1)) { kinfo("wdog", "single CPU: lockups cannot be detected"); return -1; }
    g_limit = (uint32_t)sec * CHECKS_PER_SEC;
    g_boss  = rd(LAPIC_ID) >> 24;                            /* görevler yalnızca ilk çekirdekte çalışır */
    g_reset = boot_cfg_int("panic_reboot", 0) > 0;
    idt_set_gate(VEC_WATCHDOG, (uintptr_t)watchdog_stub, GDT_KERNEL_CODE_SEL, IDT_FLAGS_KERNEL_INT);
    if (smp_call(1, guard_setup, NULL) < 0 || smp_wait(1, 2000) < 0 || !g_on) {
        kwarn("wdog", "APIC timer is not usable, lockups are not detected");
        return -1;
    }
    kinfo("wdog", "CPU 1 is watching, limit %d s", sec);
    return 0;
}

void watchdog_stop(void) { g_on = 0; }

int watchdog_nmi(const char **reason) {
    if (!g_fired) return 0;                                  /* bizim değil: donanım NMI'si */
    if (!g_on || timer_get_ticks() != g_fired_tick) return 1; /* tam o sırada düzelmiş */
    *reason = "CPU Lockup (interrupts were off too long)";
    return 0;
}

/* ── 2. Servisler ───────────────────────────────────────────────────────── */

#define MAX_BEATS 12
static struct { const char *name; uint32_t last; int late; } g_beat[MAX_BEATS];

void watchdog_beat(const char *name) {
    uint32_t fl = irq_save();
    int i = 0;
    while (i < MAX_BEATS && g_beat[i].name && g_beat[i].name != name) i++;
    if (i < MAX_BEATS) { g_beat[i].name = name; g_beat[i].last = timer_get_uptime_ms(); }
    irq_restore(fl);
}

void watchdog_scan(void) {
    static uint32_t s_prev;
    static int s_hot;
    uint32_t now = timer_get_uptime_ms();
    int slept = s_prev && now - s_prev > 3000;               /* kendimiz de çalışamadık: kimseyi suçlama */
    s_prev = now;
    for (int i = 0; i < MAX_BEATS && g_beat[i].name; i++) {
        if (slept) g_beat[i].last = now;
        int late = (int32_t)(now - g_beat[i].last) > (int32_t)WATCHDOG_LATE_MS;
        if (late == g_beat[i].late) continue;
        g_beat[i].late = late;
        kevent("watchdog", late ? "stuck" : "ok", g_beat[i].name);
        if (late) kwarn("wdog", "'%s' has not answered for %u s", g_beat[i].name, WATCHDOG_LATE_MS / 1000);
    }

    int limit, t = cpu_temperature(&limit);
    if (t < 0) return;
    if (!s_hot && t >= limit - 10)     { s_hot = 1; kevent_num("cpu", "hot", NULL, (uint32_t)t); kwarn("cpu", "%d C, limit %d C", t, limit); }
    else if (s_hot && t < limit - 20)  { s_hot = 0; kevent_num("cpu", "ok", NULL, (uint32_t)t); }
}

/* ── 3. Sıcaklık ────────────────────────────────────────────────────────── */

#define MSR_THERM_STATUS 0x19Cu
#define MSR_TEMP_TARGET  0x1A2u

static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile ("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}
static uint32_t rdmsr_lo(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return lo;
}

/* Olmayan MSR'yi okumak #GP verir: MSR_TEMP_TARGET'ın belgelendiği modeller tek tek sayılır */
static int has_sensor(void) {
    static const uint8_t MODELS[] = { 0x1A, 0x1E, 0x1F, 0x25, 0x2C, 0x2E, 0x2A, 0x2D, 0x3A, 0x3C, 0x3E, 0x3F, 0x45, 0x46 };
    uint32_t r[4];
    cpuid(0, r);
    if (r[0] < 6 || r[1] != 0x756E6547u) return 0;            /* "Genu"ineIntel */
    cpuid(6, r);
    if (!(r[0] & 1u)) return 0;
    cpuid(1, r);
    if (((r[0] >> 8) & 15u) != 6 || !(r[3] & (1u << 5))) return 0;
    uint32_t model = ((r[0] >> 4) & 15u) | ((r[0] >> 12) & 0xF0u);
    for (uint32_t i = 0; i < sizeof(MODELS); i++) if (MODELS[i] == model) return 1;
    return 0;
}

int thermal_decode(uint32_t status, uint32_t target, int *limit) {
    int max = (int)((target >> 16) & 0xFFu);
    if (max < 60 || max > 120) max = 100;                    /* BIOS yazmamış */
    *limit = max;
    if (!(status & 0x80000000u)) return -1;                  /* okuma geçersiz */
    int t = max - (int)((status >> 16) & 0x7Fu);
    return t < 0 ? -1 : t;
}

int cpu_temperature(int *limit) {
    static int s_has = -1;
    if (s_has < 0) s_has = has_sensor();
    return s_has ? thermal_decode(rdmsr_lo(MSR_THERM_STATUS), rdmsr_lo(MSR_TEMP_TARGET), limit) : -1;
}
