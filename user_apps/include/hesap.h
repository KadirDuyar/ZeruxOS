/* =============================================================================
 * ZeruX OS — Kullanıcı hesapları (libhesap.a)
 * File: user_apps/include/hesap.h
 * =============================================================================
 * Giriş ekranı, telnetd, ftpd, Ayarlar ve "config" komutu aynı kodu kullanır. Hesaplar dosyadır:
 *
 *   /disk/fat0/cfg/users.cfg      satır başına "ad tür"; herkes okur, yönetici yazar
 *   /disk/fat0/cfg/parola/<ad>    "1 <tur> <tuz> <özet>" (PBKDF2-HMAC-SHA256); yalnızca system okur ve
 *                                 yazar. Dosya yoksa hesap parolasızdır
 *   /disk/fat0/cfg/anahtar/<ad>   uzaktan giriş anahtarı (64 onaltılık hane); yalnızca system okur ve yazar.
 *                                 İmaja "make TELNET_KEY=dosya" koyar, dosya silinince geçersizdir
 *   /disk/fat0/users/<ad>         ev klasörü
 *
 * Türler: system (tek, silinemez), yonetici, kullanici. Yönetici ile standart hesabın oturumu aynı, dar
 * yetkilerle çalışır; tek fark yöneticinin kendi parolasıyla "sudo" kullanabilmesidir. Bir oturumdan
 * ötekine başka geçiş yoktur. Kuralları kernel uygular (kernel/security).
 *
 * system parolasızken açılışta doğrudan girilir; bu yüzden ikinci hesap ancak system'e parola konunca açılır.
 * Parolalı bir yönetici varsa system'e doğrudan (giriş ekranı, telnet, FTP) girilemez: yalnızca sudo.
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
const char *hesap_rol_text(int rol);                         /* "kullanici" ... : dosyadaki ad */
const char *hesap_rol_name(int rol);                         /* "user", "admin": terminaldeki ad */
int         hesap_rol_of(const char *text);                  /* ROL_* | -1; ikisini de tanır */
int         hesap_caps(int rol);                             /* oturumun taşıyabileceği yetkiler */

#define HESAP_ENEED 1000                 /* errno: önce hesaba (ekleme: system'e) parola koyulmalı */
#define HESAP_EKEEP 1001                 /* errno: bu hesabın parolası kaldırılamaz */

/* 0 | -1 (errno: EPERM yetki yok, EEXIST, EINVAL ad, ENOSPC, ENOENT, EBUSY oturumdaki hesap) */
int         hesap_add(const char *ad, int rol);              /* ev klasörünü de açar */
int         hesap_remove(const char *ad);                    /* ev klasörü yerinde kalır */
int         hesap_set_rol(const char *ad, int rol);

int         hesap_can_see(const char *ad);                   /* bu oturum hesabın parola durumunu görebilir mi */
int         hesap_has_password(const char *ad);
int         hesap_check(const char *ad, const char *parola); /* 1 = doğru; özeti okuyabilen (system) çağırır */
int         hesap_try(const char *ad, const char *parola);   /* giriş denemesi: 1 = doğru, 0 = yanlış, -N = N saniye beklemeli */
int         hesap_password(const char *ad, const char *parola);      /* "" parolayı kaldırır; ZX_CAP_USERS. 0 | -1 */
int         hesap_password_own(const char *eski, const char *yeni);  /* oturumdaki hesap, sudo eliyle. EACCES: eski yanlış, EAGAIN: bekleyin */
int         hesap_ask(const char *prompt, char out[HESAP_PASS_MAX]); /* terminalde göstermeden okur. Uzunluk | -1 */

/* sudo'yu bu girdiyle başlatır (av[0] "sudo"): pid | -1. "sudo --parola"nın çıkış kodları: */
int         hesap_sudo(const char *input, const char **av);
enum { SUDO_FAILED = 1, SUDO_WRONG = 3, SUDO_WAIT, SUDO_KEEP };

/* Doğrudan oturum açılabilir mi. Yalnızca system için "hayır" olabilir: parolalı yönetici varsa */
int         hesap_direct(const char *ad);

/* Uzaktan giriş (telnetd, ftpd). Parolasız hesap giremez */
int         hesap_remote(const char *ad, const char *parola);         /* 1 | 0: neden girilemediğini söylemez */
#define HESAP_NONCE 65                   /* 64 onaltılık hane + '\0' */
int         hesap_nonce(char out[HESAP_NONCE]);              /* her giriş denemesine yeni sayı: 0 | -1 */
/* Anahtarla giriş: answer = HMAC-SHA256(anahtar, "zerux-telnet:<ad>:<nonce>"), onaltılık. Anahtar ağdan geçmez. 1 | 0 */
int         hesap_key(const char *ad, const char *nonce, const char *answer);
int         hesap_remote_ready(int admin);                   /* girebilecek hesap var mı (admin: yönetici türünde) */

/* cfg/giris.cfg: "OTOMATIK=ad": açılışta parola sorulmadan açılan oturum. Yalnızca system yazar */
int         hesap_auto(char ad[ZX_USER_MAX]);                /* 0 | -1 yok */
int         hesap_set_auto(const char *ad);                  /* "" kaldırır. 0 | -1 */

/* cfg/console.cfg: seri konsol (UART) system'in parolasını sorsun mu; varsayılan hayır. Yalnızca system okur ve yazar */
int         console_lock(void);                              /* 1 | 0 | -1 okunamadı */
int         console_lock_set(int on);                        /* 0 | -1 (HESAP_ENEED: system'in parolası yok) */

int         hesap_me(hesap_t *out);                          /* oturumun hesabı */
int         hesap_login(const char *ad);                     /* bu işlemi o hesaba geçirir (kimlik, yetki, HOME, USER). 0 | -1 */

#endif /* _HESAP_H */
