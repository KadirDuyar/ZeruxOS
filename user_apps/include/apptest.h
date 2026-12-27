/* =============================================================================
 * ZeruX OS — Uygulamaların "<ad> test" kipi için ortak denetim
 * File: user_apps/include/apptest.h
 * =============================================================================
 * Çıktı biçimi bütün testlerle aynıdır: [PASS]/[FAIL] grup: açıklama.
 * systest her uygulamayı bu kiple çalıştırır; çıkış kodu 0 = hepsi geçti.
 */
#ifndef _APPTEST_H
#define _APPTEST_H

#include "stdio.h"

static int g_apptest_fail;

static inline void app_check(int ok, const char *what) {
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_apptest_fail++;
}

#endif /* _APPTEST_H */
