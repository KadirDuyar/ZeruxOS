#ifndef _USER_LOGIN_H
#define _USER_LOGIN_H

/* Uzaktan giriş bilgileri: /disk/fat0/cfg/login.cfg (telnetd ve ftpd ortak kullanır)
 *
 *     user=zerux
 *     password=...
 *
 * Bu, uzaktan bakım girişidir (system yetkisi). Parolası olan hesaplar (hesap.h) da uzaktan girebilir;
 * aynı adda hesap varsa yalnızca hesabın parolası geçerlidir.
 *
 * Kaynak kodda parola yoktur. Dosya yoksa login_ensure() rastgele parolalı bir
 * dosya oluşturur; dosya bozuksa ya da parola boşsa hiçbir giriş kabul edilmez. */
#define LOGIN_FILE      "/disk/fat0/cfg/login.cfg"
#define LOGIN_USER_MAX  32
#define LOGIN_PASS_MAX  64

int login_load(char user[LOGIN_USER_MAX], char pass[LOGIN_PASS_MAX]);   /* 0 | -1 */
int login_ensure(void);                                 /* 0 = hazır, 1 = yeni üretildi, -1 = hata */
/* 1 = doğru; who (ZX_USER_MAX) oturumun hesabı. Parolasız hesap uzaktan giremez */
int login_check(const char *user, const char *pass, char *who);

#endif
