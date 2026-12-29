/* =============================================================================
 * ZeruX OS — Ayarlar: ortak bildirimler
 * File: user_apps/apps/settings/settings.h
 * =============================================================================
 *   main.c   pencere, soldaki bölüm listesi, tek kopya
 *   ag.c     Ağ bölümü
 *   ses.c    Ses bölümü
 *   kullanici.c  Kullanıcılar bölümü
 *   uzak.c   Uzak bağlantı bölümü
 *   aygit.c  Aygıtlar bölümü
 *   guvenlik.c   Güvenlik bölümü
 *   dil.c    Dil bölümü
 *   form.c   alt alta metin kutuları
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
    const char *id, *title;              /* id: "settings sound" */
    void (*init)(void);                  /* bölüme her geçişte: yarım kalan form da kapanır */
    void (*refresh)(void);               /* açılınca ve saniyede bir */
    void (*draw)(zui_surface_t *s);
    int  (*event)(const struct zx_event *ev);                /* 1 = yeniden çiz */
} page_t;

extern const page_t PAGE_NET, PAGE_SOUND, PAGE_USERS, PAGE_REMOTE, PAGE_DEVICES, PAGE_SECURITY, PAGE_LANG;
int devices_test(void);                   /* aygit.c */
int net_note_test(void);                  /* ag.c: açık sayfa sınaması */

/* Ad solda, değer sağda bir satır; sonraki satırın y'si */
int32_t row(zui_surface_t *s, int32_t y, const char *name, const char *value);
void    status(zui_surface_t *s, uint32_t color, const char *text);       /* bölümün başındaki durum satırı */
void    note(zui_surface_t *s, const char *text, uint32_t color);         /* en alttaki açıklama */
#define FORM_MAX  4
#define FORM_STEP 34
typedef struct { int n; int32_t y; const char *label[FORM_MAX]; zui_textbox_t box[FORM_MAX]; } form_t;
void    form_clear(form_t *f, int32_t y);
void    form_add(form_t *f, const char *label, const char *hint, int secret, const char *text);
void    form_draw(zui_surface_t *s, const form_t *f);
int     form_event(form_t *f, const struct zx_event *ev);    /* 0, 1 = yeniden çiz, 2 = Enter. Tab ve oklar kutu değiştirir */

/* Alt programı başlatır; bitince done(çıkış kodu) çağrılır. Aynı anda tek alt program */
int     run_child(const char *program, const char *arg, void (*done)(int status));

void    reopen(void);                    /* pencere kapanıp aynı bölümde yeniden açılır */

#endif /* SETTINGS_H */
