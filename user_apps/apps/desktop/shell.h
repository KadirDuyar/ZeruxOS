/* =============================================================================
 * ZeruX OS — Masaüstü kabuğu: ortak bildirimler
 * File: user_apps/apps/desktop/shell.h
 * =============================================================================
 *   main.c    masaüstü penceresi: simgeler, seçim, sürükleme, menü, iletişim kutusu
 *   icons.c   simgelerin yeri ve seçimi (çizimsiz)
 *   bar.c     üst çubuk: açık pencereler, kullanıcı, ağ, ses, saat, kapat
 *   notify.c  bildirimler: sol üstteki kısa yazı, çan ve listesi
 *   dock.c    alttaki uygulama çekmecesi
 *   shot.c    ekran görüntüsü (PrtSc)
 *   wins.c    açık pencereler ve hangi programa ait oldukları
 *   paint.c   duvar kağıdı, saydam yüzeyler, dosya simgeleri
 */
#ifndef DK_SHELL_H
#define DK_SHELL_H

#include "icons.h"
#include "zui.h"

#define BIN_DIR "/disk/fat0/bin/"

/* ── paint.c ────────────────────────────────────────────────────────────── */
int      wall_load(const char *path, int32_t w, int32_t h);      /* bozuk ya da yoksa geçişli zemin */
void     wall_copy(zui_surface_t *dst, int32_t dx, int32_t dy, int32_t sx, int32_t sy, int32_t w, int32_t h);
uint32_t mix(uint32_t a, uint32_t b, uint32_t alpha);            /* 0 = a, 255 = b */
void     blend_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color, uint32_t alpha);
void     glass(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color, uint32_t alpha);
void     art_draw(zui_surface_t *s, int32_t x, int32_t y, const icon_t *k);         /* IC_ART x IC_ART */
void     art_ghost(zui_surface_t *s, int32_t x, int32_t y, const icon_t *k);        /* yarı saydam: sürüklenen */

/* ── wins.c ─────────────────────────────────────────────────────────────── */
typedef struct {
    int      id, pid, app;               /* app: dock'taki sıra, -1 = orada yok */
    uint32_t state, focused;
    char     title[ZX_WIN_TITLE_MAX];
} win_t;

int          wins_refresh(void);         /* 1 = bir şey değişti */
int          wins_count(void);
const win_t *wins_at(int i);             /* açılış sırasıyla: öne gelen pencere yer değiştirmez */
void         wins_click(int i);          /* arkadakini öne getirir, öndekini küçültür */
int          wins_over(int32_t x, int32_t y, int32_t w, int32_t h);         /* alana giren normal pencere var mı */
int          wins_covering(int32_t x, int32_t y);               /* noktayı örten normal pencere var mı */

/* ── bar.c ──────────────────────────────────────────────────────────────── */
#define BAR_H 36
enum { HIT_NONE = -1, HIT_LOGO = 100, HIT_BELL, HIT_USER, HIT_NET, HIT_SOUND, HIT_RESTART, HIT_SHUTDOWN };         /* 0..: pencere düğmesi */
int32_t bar_button(int32_t sw, int i, int n, int32_t *w);        /* i. düğmenin x'i */
int     bar_hit(int32_t sw, int n, int32_t x, int32_t y);
int     bar_open(int32_t sw);
void    bar_tick(int wins_changed);
void    bar_settings(const char *page);  /* Ayarlar'ı o bölümde açar */
void    bar_save_sound(void);            /* düzey değiştiyse sonraki açılış için saklar */
void    bar_reaped(int pid, int status); /* çocuk bitti: ağ ya da ses paneli kapanmış, Ayarlar'ı istemiş olabilir */

/* ── notify.c ───────────────────────────────────────────────────────────── */
#define BELL_W 32
enum { NOTE_INFO = 1, NOTE_WARN };
typedef struct {
    int         level;
    const char *sound;                   /* play.elf'in ses adı ya da NULL */
    unsigned    hour, min;
    char        text[128], open[32];     /* open: tıklanınca açılacak klasör */
} note_t;
void notify_open(void);
int  notify_tick(void);                  /* 1 = çan değişti */
void notify_add(const note_t *n);
void notify_text(int level, const char *sound, const char *text);
void notify_toggle(void);                /* listeyi açar ya da kapatır */
void notify_reaped(int pid, int status);
void notify_bell(zui_surface_t *s, int32_t x, int32_t y, int hover);
int  notify_parse(char *line, note_t *n);                    /* olay satırı -> 1; bildirilmeyecekse 0. line değişir */
int  notify_test(void);

/* ── shot.c ─────────────────────────────────────────────────────────────── */
int shot_take(int window);               /* window: yalnızca öndeki pencere. 0 | -1 */
int shot_clip(struct zx_rect *r, int32_t sw, int32_t sh);

/* ── dock.c ─────────────────────────────────────────────────────────────── */
#define DOCK_APPS 11
#define DOCK_H    84                     /* pencere yüksekliği; altta 8 piksel boşluk */
#define DOCK_CELL 64
#define DOCK_PAD  12
extern const struct dock_app { const char *label, *program, *icon; int takes_file; } DOCK_APP[DOCK_APPS];
int  dock_app_of(const char *program);   /* "aurora.elf" -> sıra | -1 */
int  dock_count(void);                   /* gösterilenler: Firefox kurulu değilse bir eksik */
int  dock_cell(int32_t x);               /* dock penceresindeki x -> sıra | -1 */
int  dock_open(int32_t sw, int32_t sh);
void dock_tick(int wins_changed);
int  dock_at(int32_t x, int32_t y);      /* ekran noktasındaki uygulama | -1 */
int  dock_wanted(int covered, int shown, int near, int edge);   /* açık durmalı mı (dock_tick) */
void dock_target(int app);               /* sürüklenen dosya üstünde: vurgula; -1 = yok */
void dock_launch(int app, const char *arg);
zui_surface_t *dock_small(int app);      /* 20x20 simge */

/* ── main.c ─────────────────────────────────────────────────────────────── */
void shell_error(const char *what);      /* errno'yu pencerede gösterir */
int  shell_sound(const char *name);      /* sistem sesi (play.elf); beklemez: pid | -1 */
int  shell_dragging(void);               /* simge sürükleniyor */
int  shell_menu_open(void);
void shell_dock_menu(int app, int32_t x, int32_t y);
void shell_user_menu(int32_t x, int32_t y);          /* hesap ayarları, oturumu kapat */

#endif /* DK_SHELL_H */
