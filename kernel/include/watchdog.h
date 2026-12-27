/* =============================================================================
 * ZeruX OS — Bekçi: kilitlenen işlemci, takılan servis, aşırı ısınma
 * File: kernel/include/watchdog.h
 * =============================================================================
 *  1. Kilitlenme: kod kesmeleri kapatıp sonsuz döngüye girerse zamanlayıcı da
 *     durur; ilk çekirdek bunu kendisi göremez. İkinci çekirdek saatin
 *     ilerlediğini izler, ilerlemiyorsa ilk çekirdeğe NMI gönderir. isr_handler()
 *     bunu sıradan bir kernel hatası gibi işler: yalnızca suçlu görev biter.
 *  2. Takılan servis: thread'ler döngüde watchdog_beat() çağırır; ses kesilirse
 *     "watchdog stuck <ad>" olayı duyurulur.
 *  3. Sıcaklık: Intel sayısal algılayıcısı; sınıra yaklaşınca "cpu hot <derece>".
 *
 * cfg/boot.cfg: watchdog=N  kilitlenme sayılacak saniye (varsayılan 10, 0: kapalı)
 */
#ifndef WATCHDOG_H
#define WATCHDOG_H

#include <stdint.h>

#define WATCHDOG_LATE_MS 10000u

/* klogd, flushd ve watchdogd thread'lerini başlatır (kernel/services.c) */
void services_start(void);

/* İkinci çekirdekte nöbeti başlatır. 0 | -1: tek çekirdek ya da kapalı */
int  watchdog_start(void);
/* Kernel panic: kesmeler bilerek kapalı, artık uyarma */
void watchdog_stop(void);
/* isr_handler, NMI: 1 = kilitlenme yok, dön; 0 = hata say. reason nedeni alır */
int  watchdog_nmi(const char **reason);

/* "Yaşıyorum". name sabit bir metin olmalı (işaretçisi saklanır) */
void watchdog_beat(const char *name);
/* watchdogd saniyede bir çağırır */
void watchdog_scan(void);

/* Derece | -1: algılayıcı yok ya da okuma geçersiz */
int  cpu_temperature(int *limit);

/* Sınanabilsin diye ayrı: IA32_THERM_STATUS ve MSR_TEMPERATURE_TARGET değerlerinden derece */
int  thermal_decode(uint32_t status, uint32_t target, int *limit);

#endif /* WATCHDOG_H */
