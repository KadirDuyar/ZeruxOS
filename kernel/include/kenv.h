/* =============================================================================
 * ZeruX OS — Sistem Ortam Değişkenleri (kernel tarafı)
 * File: kernel/include/kenv.h
 * =============================================================================
 * Linux'ta kernel ortam değişkenlerini YÖNETMEZ: execve() ile gelen envp'yi
 * yeni işlemin yığınına koyar, gerisi libc'nin (environ/getenv/setenv) işidir.
 *
 * ZeruX'ta da kullanıcı işlemleri için durum budur. kenv yalnızca kernel'in
 * KENDİSİNİN başlattığı işlemler (kernel shell'i, masaüstü) için başlangıç
 * ortamını tutar — Linux'ta init'in /etc/environment'tan kurduğu ortama denk.
 * Aşama 2'de init kullanıcı alanına taşındığında bu tablo yalnızca PID 1'in
 * ortamını besleyecek.
 * =============================================================================
 */
#ifndef KENV_H
#define KENV_H

#include <stdint.h>

#define KENV_MAX_VARS   48
#define KENV_ENTRY_MAX  256   /* "AD=DEĞER\0" */

/* Oturumdaki kullanıcı. Giriş ekranı gelene kadar tek kullanıcı vardır: system */
#define KENV_USER "system"
#define KENV_USERS_DIR "/disk/fat0/users"
#define KENV_HOME KENV_USERS_DIR "/" KENV_USER

const char *kenv_get(const char *name);                 /* NULL = tanımsız */
int         kenv_set(const char *name, const char *value); /* 0 | -errno */
int         kenv_unset(const char *name);               /* 0 | -ENOENT */
int         kenv_count(void);
const char *kenv_entry(int index);                      /* "AD=DEĞER" | NULL */

#endif /* KENV_H */
