/* =============================================================================
 * ZeruX OS — Çok çekirdek (SMP)
 * File: kernel/include/smp.h
 * =============================================================================
 * Bugünkü durum: diğer çekirdekler açılışta uyandırılır ve hlt'de iş bekler.
 * Görevler hâlâ yalnızca ilk çekirdekte (0) çalışır; smp_call() ile verilen iş
 * bir görev DEĞİLDİR: uyuyamaz, görev/dosya/ağ/log fonksiyonu çağıramaz ve ortak
 * veriye yalnızca spinlock ile dokunur.
 */
#ifndef SMP_H
#define SMP_H

#include <stdint.h>

#define SMP_MAX_CPUS 16

extern volatile uint8_t *g_lapic;    /* yerel APIC yazmaçları; NULL: kullanılamıyor */

void smp_init(void);                 /* kesmeler açıkken, heap ve VBE hazırken çağrılır */
int  smp_cpu_found(void);            /* MADT'deki işlemci sayısı (en az 1) */
int  smp_cpu_online(void);           /* çalışan işlemci sayısı (en az 1) */
int  smp_is_online(int cpu);
int  smp_cpu_index(void);            /* bu kodu çalıştıran işlemci: 0 = ilk çekirdek */

/* cpu'da fn(arg) başlatır. 0 = başladı, -1 = işlemci yok ya da meşgul */
int  smp_call(int cpu, void (*fn)(void *), void *arg);
/* İşin bitmesini bekler. 0 = bitti, -1 = zaman aşımı */
int  smp_wait(int cpu, uint32_t timeout_ms);

/* Diğer çekirdekte işlemci hatası: raporlandıktan sonra o çekirdeği durdurur */
void smp_halt_self(void) __attribute__((noreturn));

#endif /* SMP_H */
