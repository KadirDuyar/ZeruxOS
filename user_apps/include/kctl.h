/* =============================================================================
 * ZeruX OS — Kernel konsol komutu çalıştırma (/live/ctl)
 * File: user_apps/include/kctl.h
 * =============================================================================
 */
#ifndef _KCTL_H
#define _KCTL_H

/* Komutu çalıştırır, çıktısını out'a yazar (her zaman '\0' ile biter; out NULL olabilir).
 * Komut bitene kadar bekler. Okunan bayt sayısı, hata durumunda -1. */
int kctl(const char *cmd, char *out, int cap);

#endif /* _KCTL_H */
