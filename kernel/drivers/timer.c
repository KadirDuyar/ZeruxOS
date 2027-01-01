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

#define CAL_TICKS 32u                    /* hız bu kadar vuruşta bir ölçülür; ikinin kuvveti */
static uint64_t          g_tick_tsc, g_cal_tsc;      /* son vuruşta ve son ölçümde TSC */
static uint32_t          g_per_tick, g_ns_mult;      /* bir vuruştaki TSC; TSC başına ns << 22 */

/* =============================================================================
 * timer_callback() — IRQ0 Interrupt Service Routine (ISR)
 * =============================================================================
 * Her 10 ms'de (100 Hz modunda) donanım tarafından çağrılır.
 */
void timer_increment_tick(void) {
    uint64_t now = cpu_rdtsc();
    g_timer_ticks++;
    g_tick_tsc = now;
    if (g_timer_ticks % CAL_TICKS) return;
    /* TSC'nin hızı bilinmez, sürekli yeniden ölçülür. Kayıp vuruş yalnızca hızı büyük gösterir: saat ileri kaçmaz */
    uint64_t per_tick = (now - g_cal_tsc) / CAL_TICKS;
    if (g_cal_tsc && per_tick >= 100000u && per_tick < 0xFFFFFFFFu) {
        g_per_tick = (uint32_t)per_tick;
        g_ns_mult  = cpu_div64(((uint64_t)g_ms_per_tick * 1000000u) << 22, g_per_tick);
    }
    g_cal_tsc = now;
}

/* =============================================================================
 * timer_get_ns() — açılıştan beri geçen süre (ns), hiç geri gitmez
 * =============================================================================
 * Son vuruşun zamanı + o andan beri geçen TSC. Bir sonraki vuruşu geçemez; böylece
 * timer_get_uptime_ms() ile hep aynı 10 ms'nin içindedir. İlk 0,6 sn'de vuruş adımlıdır.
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

    /* PIT Komut Baytı: 0x36
     *   Bit 7-6 : 00 -> Channel 0
     *   Bit 5-4 : 11 -> Access Mode: LSB sonra MSB oku/yaz
     *   Bit 3-1 : 011-> Operating Mode: Mode 3 (Square Wave Generator)
     *   Bit 0   : 0  -> 16-bit Binary Counter
     */
    outb_p(PIT_COMMAND_PORT, 0x36);

    /* Divisor değerini LSB ve MSB olarak 0x40 portuna gönder */
    outb_p(PIT_CHANNEL0_DATA, (uint8_t)(divisor & 0xFF));
    outb_p(PIT_CHANNEL0_DATA, (uint8_t)((divisor >> 8) & 0xFF));

    /* IRQ0 işleyicisini scheduler_init() kurar (tick + uyandırma + zaman dilimi) */
    kdbg("timer", "PIT %u Hz (%u ms tick)", frequency_hz, g_ms_per_tick);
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
