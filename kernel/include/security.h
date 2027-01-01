/* =============================================================================
 * ZeruX OS — Program yetkileri
 * File: kernel/include/security.h
 * =============================================================================
 * Her kullanıcı işleminin bir kimliği (çalıştırılan dosyanın tam yolu) ve bir yetki
 * maskesi (ZX_CAP_*, zerux/abi.h) vardır. İkisini de kernel belirler:
 *
 *   yetki = programın kendi izni & başlatanın yetkisi
 *
 * Böylece terminalden açılan program terminalin gücünü almaz; izinsiz bir program da
 * terminali ya da telnetd'yi çalıştırıp onların eliyle iş gördüremez. Kernel'in başlattığı
 * program (init, masaüstü simgeleri) yalnızca kendi iznini alır.
 *
 * Her işlem bir de kullanıcınındır (task_t.user, başlatandan miras). Giriş ekranı ve telnetd, parolayı
 * doğruladıktan sonra sec_login() ile kimliği değiştirir ve oturumun yetkilerini bırakır: system dışındaki
 * hiçbir oturum (yönetici dahil) ZX_CAP_USERS, SYSFILES, CONTROL... taşıyamaz.
 *
 * Bunun tek istisnası SUID programdır: başlatanın yetkisiyle sınırlanmaz ve system kimliğine geçebilir.
 * Yalnızca bin/sudo.elf böyledir; parolayı kendisi sorar. İzin biti diskte değil security.c'nin
 * tablosundadır: dosyayı yazmak, kopyalamak ya da adını almak kimseye bu gücü vermez. Parola ve hesap
 * türü kernel'in bilmediği dosyalardır (cfg/parola, cfg/users.cfg; user_apps/libc/hesap.c).
 *
 * Kernel thread'leri denetlenmez. boot.cfg: security=enforce (varsayılan) | log
 * =============================================================================
 */
#ifndef SECURITY_H
#define SECURITY_H

#include <stdint.h>
#include "task.h"
#include "zerux/abi.h"

/* Yoldaki programın izni. Yalnızca /disk/fat0/bin içindeki dosyaların izni olabilir:
 * oraya yazmak da izin istediğinden dosyayı kopyalamak ya da adını almak bir şey kazandırmaz. */
uint32_t sec_image_caps(const char *path);

/* Bu yolu açmak (write: yazmak, silmek, adını değiştirmek) için gereken yetki; 0 = serbest.
 * Birden çok bit varsa herhangi biri yeter. Yol vfs_path_normalize'dan geçmiş olmalıdır. */
uint32_t sec_path_need(const char *path, int write);

/* Yol user'dan başkasının mı? 0: hayır, 1: evet (ZX_CAP_USERS gerekir), 2: kimse yazamaz (system'in dosyası).
 * Diskin ortak yerlerine yazmak da 1'dir; bin ve cfg'nin kendi yetkisi vardır. */
int      sec_path_foreign(const char *user, const char *path, int write);

/* t'yi user yapar, yetkilerinden yalnızca keep'tekiler kalır. Kalan yetkiler | -errno */
int      sec_login(task_t *t, const char *user, uint32_t keep);

/* t'ye path'in kimliğini verir. launcher: başlatan görev (execve'de t'nin kendisi) */
void     sec_set_identity(task_t *t, const char *path, const task_t *launcher);

/* Çalışan görevde need'deki yetkilerden biri var mı? Loga yazmaz. */
int      sec_has(uint32_t need);

/* 0 | -ZX_EPERM. Ret loga "audit" etiketiyle yazılır; security=log ise yalnızca yazılır. */
int      sec_check(uint32_t need, const char *object);
int      sec_check_path(const char *path, int write);

/* bind: sistem hizmetlerinin portlarını (1024 altı ve FTP) yalnızca system dinler; yoksa kapalı bir servisin
 * yerine geçen program parola toplayabilir. 0 | -ZX_EPERM */
int      sec_check_port(uint32_t port);
/* Pencereyi öne getirmek, küçültmek: kendisininki, aynı kullanıcının aynı programı ya da ZX_CAP_UI_SYSTEM */
int      sec_check_window(int32_t owner_pid);

/* Program çalıştırılabilir mi: bin ve kullanıcının kendi klasörü; var, USB bellek ve başkasının klasörü değil.
 * Servisler (init, giris, httpd...) yalnızca system oturumunda. */
int      sec_check_exec(const char *path);
int      sec_can_exec(const char *user, const char *path);

/* stat() için rwx bitleri ve sahibi: yukarıdaki kuralların görünümü */
uint32_t sec_mode(const char *path, int dir, char owner[ZX_USER_MAX]);

/* Parola denemesi: ZX_SEC_ATTEMPT */
int      sec_attempt(const char *user, int ok, uint32_t now_ms);

/* stat ve chdir: başka programın veri klasöründe hangi dosyaların olduğu da öğrenilemesin */
int      sec_check_visit(const char *path);

/* Her programın kendi klasörü vardır: /disk/fat0/data/<ad>, system'den başka kullanıcılarda
 * /disk/fat0/users/<kullanıcı>/data/<ad>. Yalnızca o program (ve ZX_CAP_FILES
 * olanlar) girebilir. app: çalıştırılan dosyanın yolu; bin dışındaki programın klasörü olmaz. */
int      sec_owns_path(const char *user, const char *app, const char *path);
int      sec_data_dir(const char *user, const char *app, char *out, uint32_t max);     /* uzunluk | -errno */
/* ── Kaynak sınırları ───────────────────────────────────────────────────────
 * Tablolar bütün sistemde ortaktır. system dışındaki bir kullanıcı en çok kendi payını, hepsi
 * birlikte en çok ALL kadarını alır; kalan yer system'in ve kernel'indir. */
#define SEC_USER_PROCS    64
#define SEC_USER_THREADS 512         /* 32 bitte 4096 kernel yığını vardır */
#define SEC_USER_FILES  1280
#define SEC_ALL_FILES   1664         /* VFS_MAX_FDS: 2048 */
#define SEC_USER_SOCKETS  32
#define SEC_ALL_SOCKETS   48         /* MAX_BSD_SOCKETS: 64 */
#define SEC_USER_UNIX    512
#define SEC_ALL_UNIX     768         /* UNIX_MAX: 1024 */
#define SEC_USER_EVENTS    8
#define SEC_ALL_EVENTS    12         /* EVENT_SUBS: 16 */

/* Sınıra tabi kullanıcının adı; system ve kernel thread'leri için "" */
const char *sec_quota_user(void);

/* Tablonun n kaydındaki sahip alanlarını sayar (boş kaydın sahibi "" olmalı). Yeni bir kayda yer
 * varsa adı owner'a yazar ve 1 döner. Kesmeler kapalı çağrılır. */
int      sec_quota_take(char owner[ZX_USER_MAX], const char *first, uint32_t stride, uint32_t n, uint32_t mine, uint32_t all);
void     sec_init(void);                                             /* diskler bağlandıktan sonra */

#endif /* SECURITY_H */
