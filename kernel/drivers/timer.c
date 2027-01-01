/* =============================================================================
 * ZeruX OS — Programmable Interval Timer (PIT) Driver Implementasyonu
 * File: kernel/drivers/timer.c
 * =============================================================================
 *
 * Bu dosya PIT Channel 0 donanımını konfigüre eder, IRQ0 kesmelerini işler,
 * sistem uptime süresini tutar ve milisaniye hassasiyetli `timer_sleep_ms` sunar.
 * =============================================================================
 */

#include "klog.h"
#include "timer.h"
#include "irq.h"
#include "ports.h"
#include "serial.h"
#include "cpu.h"

static volatile uint32_t g_timer_ticks   = 0;
static uint32_t          g_timer_freq_hz = KERNEL_HERTZ;
static uint32_t          g_ms_per_tick   = 10;

/* ── Kaçan vuruşlar ───────────────────────────────────────────────────────
 * Kesmeler 10 ms'den uzun kapalı kalırsa aradaki vuruşlar teke iner. Her vuruşta PIT sayacından vuruşun tam anı
 * (TSC olarak) bulunur: iki an arası hep vuruş süresinin tam katıdır, kat sayısı sayaca eklenir.
 * TSC'nin hızı vuruşlardan tahmin edilmez (gecikmiş tek vuruş saati hızlandırırdı), sayaçtan ölçülür: measure_rate() */
#define CLEAN_TICKS 32u                  /* kayıpsız bu kadar vuruşta bir hız inceltilir */
#define ODD_TICKS   32u                  /* arka arkaya bu kadar vuruş kayıplıysa TSC'nin hızı değişmiştir: yeniden ölçülür */
#define LOST_MAX    6000u                /* daha uzunu (1 dk) kayıp vuruş değil, TSC'nin atlamasıdır */
static uint32_t          g_divisor;
static uint64_t          g_tick_tsc, g_clean_tsc;    /* son vuruşun ve inceltmenin başladığı vuruşun anı */
static uint32_t          g_per_tick, g_ns_mult;      /* bir vuruştaki TSC (0: ölçülemedi); TSC başına ns << 22 */
static uint32_t          g_clean, g_odd;

static void set_rate(uint64_t per_tick) {
    if (per_tick < 100000u || per_tick >= 0xFFFFFFFFu) return;
    g_per_tick = (uint32_t)per_tick;
    g_ns_mult  = cpu_div64(((uint64_t)g_ms_per_tick * 1000000u) << 22, g_per_tick);
}

/* PIT sayacı (g_divisor'dan 1'e iner) ve okunduğu an. Üç okumanın en kısası: araya sanal makinenin duruşu girmiş olabilir */
static uint32_t sample(uint64_t *at) {
    uint64_t best = ~0ull;
    uint32_t left = 0;
    for (int i = 0; i < 3; i++) {
        uint64_t before = cpu_rdtsc();
        outb(PIT_COMMAND_PORT, 0x00);                        /* kanal 0'ın sayacını dondur */
        uint64_t took = cpu_rdtsc() - before;
        uint32_t v = inb(PIT_CHANNEL0_DATA);
        v |= (uint32_t)inb(PIT_CHANNEL0_DATA) << 8;
        if (took >= best) continue;
        best = took;
        *at  = before + took / 2;
        left = v;
    }
    return left;
}

/* Bir vuruşun içinde sayacın inişi TSC ile ölçülür; beş ölçümün ortancası. Ölçülemezse 0 */
static uint32_t measure_rate(void) {
    uint32_t rate[5], polls = 0;
    for (int n = 0; n < 5; ) {
        uint64_t t1, t2;
        uint32_t c1, c2;
        while ((c1 = sample(&t1)) < g_divisor / 4 * 3 || c1 > g_divisor) if (++polls > 100000u) return 0;
        while ((c2 = sample(&t2)) > g_divisor / 4 && c2 < c1 + g_divisor / 16) if (++polls > 100000u) return 0;
        if (c2 >= c1 || t2 - t1 >= 0xFFFFFFFFu / 2) { if (++polls > 100000u) return 0; continue; }         /* vuruş arada bitmiş */
        uint32_t r = (uint32_t)(((uint64_t)cpu_div64((t2 - t1) << 8, c1 - c2) * g_divisor) >> 8);
        int i = n++;
        for (; i > 0 && rate[i - 1] > r; i--) rate[i] = rate[i - 1];
        rate[i] = r;
    }
    return rate[2];
}

/* Bu kesme kaç vuruşa karşılık; 0: bu vuruş bir önceki kesmede sayıldı */
static uint32_t ticks_until(uint64_t edge) {
    uint64_t gap = edge > g_tick_tsc ? edge - g_tick_tsc : 0;
    if (!g_per_tick) return 1;
    if (!g_tick_tsc || gap >= (uint64_t)g_per_tick * LOST_MAX) { g_clean = 0; return 1; }
    uint32_t n = cpu_div64(gap + g_per_tick / 2, g_per_tick);
    if (n == 1) { g_odd = 0; return 1; }
    g_clean = 0;
    if (++g_odd < ODD_TICKS) return n;
    g_odd = 0;
    set_rate(measure_rate());
    return 1;
}

/* =============================================================================
 * timer_increment_tick() — her vuruşta (100 Hz) scheduler'ın IRQ0 işleyicisi çağırır
 * =============================================================================
 */
void timer_increment_tick(void) {
    uint64_t edge = 0;
    uint32_t left = sample(&edge);
    if (g_per_tick && left <= g_divisor) edge -= cpu_div64((uint64_t)(g_divisor - left) * g_per_tick, g_divisor);
    uint32_t n = ticks_until(edge);
    if (!n) return;
    g_timer_ticks += n;
    g_tick_tsc = edge;
    if (!g_clean) g_clean_tsc = edge;
    if (g_clean++ < CLEAN_TICKS) return;
    uint64_t rate = (edge - g_clean_tsc) / CLEAN_TICKS;
    uint32_t slack = g_per_tick / 64;
    g_clean = 0;
    if (!g_per_tick || (rate > g_per_tick - slack && rate < (uint64_t)g_per_tick + slack)) set_rate(rate);
    else set_rate(measure_rate());
}

/* =============================================================================
 * timer_get_ns() — açılıştan beri geçen süre (ns), hiç geri gitmez
 * =============================================================================
 * Son vuruşun zamanı + o andan beri geçen TSC. Bir sonraki vuruşu geçemez; böylece
 * timer_get_uptime_ms() ile hep aynı 10 ms'nin içindedir.
 */
uint64_t timer_get_ns(void) {
    uint32_t fl = irq_save();
    uint64_t base = (uint64_t)g_timer_ticks * g_ms_per_tick * 1000000u, past = cpu_rdtsc() - g_tick_tsc;
    if (past >= g_per_tick) past = g_per_tick ? g_per_tick - 1 : 0;
    uint64_t ns = base + ((past * g_ns_mult) >> 22);
    irq_restore(fl);
    return ns;
}

/* since anından beri ms dolduysa 0, yoksa kalan süreden uzun olmayan bir bekleme (en az 1). 64 bitlik bölme yok */
uint32_t timer_left_ms(uint64_t since, uint32_t ms) {
    uint64_t passed = timer_get_ns() - since, all = (uint64_t)ms * 1000000u;
    return passed >= all ? 0 : (uint32_t)((all - passed) >> 20) + 1;
}

/* =============================================================================
 * timer_init() — PIT Donanımını Programla & IRQ0 Handler Kaydet
 * =============================================================================
 */
void timer_init(uint32_t frequency_hz) {
    if (frequency_hz == 0) frequency_hz = 100;
    g_timer_freq_hz = frequency_hz;
    g_ms_per_tick   = 1000 / frequency_hz;

    /* Divisor hesabı: 1193182 / frekans (örn: 100 Hz için 11931) */
    uint32_t divisor = PIT_BASE_FREQUENCY / frequency_hz;
    if (divisor > 65535) divisor = 65535;

    g_divisor = divisor;

    /* PIT Komut Baytı: 0x34
     *   Bit 7-6 : 00 -> Channel 0
     *   Bit 5-4 : 11 -> Access Mode: LSB sonra MSB oku/yaz
     *   Bit 3-1 : 010-> Operating Mode: Mode 2 (Rate Generator): sayaç vuruştan beri geçeni gösterir
     *   Bit 0   : 0  -> 16-bit Binary Counter
     */
    outb_p(PIT_COMMAND_PORT, 0x34);

    /* Divisor değerini LSB ve MSB olarak 0x40 portuna gönder */
    outb_p(PIT_CHANNEL0_DATA, (uint8_t)(divisor & 0xFF));
    outb_p(PIT_CHANNEL0_DATA, (uint8_t)((divisor >> 8) & 0xFF));

    uint32_t fl = irq_save();
    set_rate(measure_rate());
    irq_restore(fl);

    /* IRQ0 işleyicisini scheduler_init() kurar (tick + uyandırma + zaman dilimi) */
    kdbg("timer", "PIT %u Hz (%u ms tick), TSC %u kHz", frequency_hz, g_ms_per_tick, g_per_tick / g_ms_per_tick);
}

/* =============================================================================
 * timer_get_ticks() — Toplam System Tick Sayısını Döner
 * =============================================================================
 */
uint32_t timer_get_ticks(void) {
    return g_timer_ticks;
}

/* =============================================================================
 * timer_get_uptime_ms() — Geçen Uptime Süresini (ms) Döner
 * =============================================================================
 */
uint32_t timer_get_uptime_ms(void) {
    return g_timer_ticks * g_ms_per_tick;
}

/* =============================================================================
 * timer_sleep_ms() — Milisaniye Cinsinden Bekleme (CPU Halt Uykusu)
 * =============================================================================
 * Meşgul döngü (busy-loop) yerine CPU'yu HLT modunda tutarak enerji tasarrufu sağlar.
 */
void timer_sleep_ms(uint32_t ms) {
    uint32_t ticks_to_wait = (ms * g_timer_freq_hz) / 1000;
    if (ticks_to_wait == 0) ticks_to_wait = 1;

    uint32_t target_ticks = g_timer_ticks + ticks_to_wait;
    while ((int32_t)(g_timer_ticks - target_ticks) < 0) {
        cpu_hlt();   /* tek HLT: bir sonraki kesmeyi bekle (cpu_halt sonsuz döngüdür!) */
    }
}
