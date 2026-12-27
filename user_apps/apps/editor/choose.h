/* =============================================================================
 * ZeruX OS — Metin Düzenleyici: dosya seçme kutusu (Aç / Farklı kaydet)
 * File: user_apps/apps/editor/choose.h
 * =============================================================================
 */
#ifndef ED_CHOOSE_H
#define ED_CHOOSE_H

#include "zui.h"

void choose_open(int save, const char *path);            /* path: başlangıç dosyası ya da klasörü */
int  choose_active(void);
int  choose_saving(void);                                /* son açılış "Farklı kaydet" miydi */
void choose_draw(zui_surface_t *s);
/* 0 = etkisiz, 1 = yeniden çiz (kapanmış da olabilir), 2 = seçildi: yol out'ta (ZX_PATH_MAX) */
int  choose_event(const struct zx_event *ev, char *out);

#endif /* ED_CHOOSE_H */
