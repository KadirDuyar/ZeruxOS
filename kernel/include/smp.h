/* =============================================================================
 * ZeruX OS — Çok çekirdek (SMP)
 * File: kernel/include/smp.h
 * =============================================================================
 * Kernel kodu yalnızca ilk çekirdekte (0) çalışır. Öteki çekirdekler program kodu yürütür:
 * sırası gelmeyen program onlara devredilir, sistem çağrısında, hatada ya da süresi dolunca
 * kaldığı yerden sürdürülmek üzere geri gelir. Kernel verisine kilit bu yüzden gerekmez.
 *
 * smp_call() ile verilen iş bir görev DEĞİLDİR: uyuyamaz, görev/dosya/ağ/log fonksiyonu
 * çağıramaz ve ortak veriye yalnızca spinlock ile dokunur.
 */
#ifndef SMP_H
#define SMP_H

#include <stdint.h>

#define SMP_MAX_CPUS 16
#define VEC_IPI      0xF0u

struct task;
struct page_directory;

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

/* ── Program devri: smp_go_home() dışında hepsi ilk çekirdekte, kesmeler kapalı ── */
void smp_collect(void);              /* dönen programları hazır yapar */
void smp_share(void);                /* bekleyen programları boş çekirdeklere verir */
void smp_tick(void);                 /* bekleyen varken süresi dolanları geri çağırır */
void smp_recall(struct task *t);     /* t öteki çekirdekteyse gelmesini bekler */
void smp_recall_space(const struct page_directory *pdir);   /* bu haritayı kullanan herkesi; TLB'leri de böylece temizlenir */
void smp_recall_partners(const struct task *t);   /* t'nin belleğine yazabilecekleri: thread'leri ve bellek paylaşan işlemler */
const struct task *smp_task_on(int cpu, uint32_t *given);   /* o çekirdekteki program ya da NULL; given: bugüne dek verilen */
void smp_ipi(int from_user);         /* VEC_IPI geldi (her çekirdekte) */
/* Öteki çekirdekte, program kodundan kernel'e girişte ilk iş: ilk çekirdekte döner.
 * in_user: yalnızca süresi doldu, kernel'den isteği yok */
void smp_go_home(int in_user);

/* Diğer çekirdekte işlemci hatası: raporlandıktan sonra o çekirdeği durdurur */
void smp_halt_self(void) __attribute__((noreturn));

#endif /* SMP_H */
