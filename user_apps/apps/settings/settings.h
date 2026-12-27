/* =============================================================================
 * ZeruX OS — Ayarlar: ortak bildirimler
 * File: user_apps/apps/settings/settings.h
 * =============================================================================
 *   main.c   pencere, soldaki bölüm listesi, tek kopya
 *   ag.c     Ağ bölümü
 *   ses.c    Ses bölümü
 *
 * Yeni bölüm: kendi dosyasında bir page_t tanımla, main.c'deki PAGES dizisine ekle.
 */
#ifndef SETTINGS_H
#define SETTINGS_H

#include "zui.h"

#define PAGE_X 172                       /* bölümün sol kenarı */
#define PAGE_W 452
#define ROW_H  24
#define WIN_W  (PAGE_X + PAGE_W + 16)
#define WIN_H  420

typedef struct {
    const char *id, *title;              /* id: "settings ses" */
    void (*init)(void);
    void (*refresh)(void);               /* açılınca ve saniyede bir */
    void (*draw)(zui_surface_t *s);
    int  (*event)(const struct zx_event *ev);                /* 1 = yeniden çiz */
} page_t;

extern const page_t PAGE_NET, PAGE_SOUND;

/* Ad solda, değer sağda bir satır; sonraki satırın y'si */
int32_t row(zui_surface_t *s, int32_t y, const char *name, const char *value);
void    status(zui_surface_t *s, uint32_t color, const char *text);       /* bölümün başındaki durum satırı */
void    note(zui_surface_t *s, const char *text, uint32_t color);         /* en alttaki açıklama */
/* Alt programı başlatır; bitince done(çıkış kodu) çağrılır. Aynı anda tek alt program */
int     run_child(const char *program, const char *arg, void (*done)(int status));

#endif /* SETTINGS_H */
