/* =============================================================================
 * ZeruX OS — Kernel regresyon testleri
 * File: kernel/include/selftest.h
 * =============================================================================
 */
#ifndef SELFTEST_H
#define SELFTEST_H

/* Tüm kernel testlerini çalıştırır (kesmeler açık, bir thread içinde çağrılmalı).
 * Dönüş: başarısız test sayısı; -1 = çalıştırılamadı (zaten çalışıyor
 * veya bir kullanıcı işleminin içinden çağrıldı). */
int  selftest_run(void);

/* Aynı testleri kendi thread'inde başlatır ve beklemez; sonuçlar kernel loguna yazılır. 0 | -1 */
int  selftest_start(void);

/* boot.cfg'de test=1 ise çağrılır: kernel testleri + abitest.elf + systest.elf
 * çalışır, sonuç QEMU'nun isa-debug-exit aygıtına yazılır (bkz. "make test"). */
void selftest_start_test_mode(void);

/* kernel_panic() çağırır: test modundaysa QEMU'yu "panic" koduyla kapatır. */
void selftest_on_panic(void);

void faultinject_start(void);   /* kernel/tests/faultinject.c */

#endif /* SELFTEST_H */
