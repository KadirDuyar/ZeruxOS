/* =============================================================================
 * ZeruX OS — Kullanıcı hesapları (libhesap.a)
 * File: user_apps/include/hesap.h
 * =============================================================================
 * Giriş ekranı, telnetd, ftpd, Ayarlar ve "ayar" komutu aynı kodu kullanır. Hesaplar dosyadır:
 *
 *   /disk/fat0/cfg/users.cfg      satır başına "ad tür"; herkes okur, yönetici yazar
 *   /disk/fat0/cfg/parola/<ad>    "1 <tur> <tuz> <özet>" (PBKDF2-HMAC-SHA256); yalnızca sahibi ve
 *                                 yönetici. Dosya yoksa hesap parolasızdır
 *   /disk/fat0/users/<ad>         ev klasörü
 *
 * Türler: system (tek, silinemez) > yonetici (hesapları ve sistemi yönetir) > kullanici (yalnızca
 * kendi dosyaları). Kuralları kernel uygular: hesap_login() türün sahip olmadığı yetkileri bırakır.
 */
#ifndef _HESAP_H
#define _HESAP_H

#include <zerux/abi.h>

#define HESAP_MAX      16
#define HESAP_PASS_MAX 64                /* sondaki '\0' dahil */
#define HESAP_SYSTEM   "system"

enum { ROL_KULLANICI, ROL_YONETICI, ROL_SYSTEM };

typedef struct {
    char ad[ZX_USER_MAX];
    int  rol;
} hesap_t;

int         hesap_list(hesap_t *out, int max);               /* sayı; ilk sıra hep system */
int         hesap_find(const char *ad, hesap_t *out);        /* 0 | -1 */
int         hesap_name_ok(const char *ad);                   /* a-z 0-9 _ - , harfle başlar */
const char *hesap_rol_text(int rol);                         /* "kullanici" ... : dosyadaki ve terminaldeki ad */
int         hesap_rol_of(const char *text);                  /* ROL_* | -1 */
int         hesap_caps(int rol);                             /* oturumun taşıyabileceği yetkiler */

/* 0 | -1 (errno: EPERM yetki yok, EEXIST, EINVAL ad, ENOSPC, ENOENT, EBUSY oturumdaki hesap) */
int         hesap_add(const char *ad, int rol);              /* ev klasörünü de açar */
int         hesap_remove(const char *ad);                    /* ev klasörü yerinde kalır */
int         hesap_set_rol(const char *ad, int rol);

int         hesap_can_see(const char *ad);                   /* bu oturum hesabın parolasını yönetebilir mi (var mı, değiştir) */
int         hesap_has_password(const char *ad);
int         hesap_check(const char *ad, const char *parola); /* 1 = doğru. Parolasız hesap yalnızca boş parolayı kabul eder */
int         hesap_password(const char *ad, const char *parola);      /* "" parolayı kaldırır. 0 | -1 */

int         hesap_me(hesap_t *out);                          /* oturumun hesabı */
int         hesap_login(const char *ad);                     /* bu işlemi o hesaba geçirir (kimlik, yetki, HOME, USER). 0 | -1 */

#endif /* _HESAP_H */
