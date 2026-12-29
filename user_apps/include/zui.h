/* =============================================================================
 * ZeruX OS — Kullanıcı Alanı Arayüz Kütüphanesi (libzui.a)
 * File: user_apps/include/zui.h
 * =============================================================================
 * Tüm masaüstü uygulamaları aynı tema, köşe yarıçapı, boşluk, yazı tipi,
 * başlık çubuğu, düğme, metin kutusu, menü ve resim yükleyicisini buradan alır.
 */
#ifndef _ZUI_H
#define _ZUI_H

#include <stdint.h>
#include <zerux/abi.h>
#include "zwin.h"

/* ── Tema (tek kaynak, başlangıç değerleri kernel/include/theme.h) ──────── */
typedef struct {
    uint32_t black;
    uint32_t bg_deep;
    uint32_t bg;
    uint32_t panel;
    uint32_t raised;
    uint32_t border;
    uint32_t accent;
    uint32_t accent_hi;
    uint32_t title_top;
    uint32_t title_bot;
    uint32_t text;
    uint32_t text_dim;
    uint32_t white;
    uint32_t ok;
    uint32_t warn;
    uint32_t error;
    uint32_t close;

    int32_t  radius;
    int32_t  pad;
    int32_t  font_w;
    int32_t  font_h;
    int32_t  titlebar_h;
    int32_t  taskbar_h;
    int32_t  border_w;
} zui_theme_t;

const zui_theme_t *zui_theme_get(void);
void zui_theme_reset(void);
void zui_theme_set(const zui_theme_t *t);
#define ZUI_THEME_PATH "/disk/fat0/cfg/theme.cfg"
int  zui_theme_load_cfg(const char *path); /* eksik/bozuksa varsayılanları korur */

/* ── Yüzey (çizim hedefi) ───────────────────────────────────────────────── */
typedef struct {
    uint32_t *pixels;
    int32_t   w, h;
    int32_t   pitch;       /* satır başına piksel */
    int32_t   clip_x, clip_y, clip_w, clip_h;
    int       owns_pixels; /* 1 = zui_image_destroy() free() eder */
    int32_t   file_w, file_h; /* küçültülerek açılan resmin dosyadaki boyu; yoksa 0 */
} zui_surface_t;

void zui_surface_wrap(zui_surface_t *s, uint32_t *pixels, int32_t w, int32_t h, int32_t pitch);
void zui_set_clip(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h);
void zui_reset_clip(zui_surface_t *s);
void zui_clear(zui_surface_t *s, uint32_t color);

/* ── 2D çizim temel işlevleri ───────────────────────────────────────────── */
void zui_put_pixel(zui_surface_t *s, int32_t x, int32_t y, uint32_t color);
void zui_draw_line(zui_surface_t *s, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color);
void zui_draw_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void zui_fill_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void zui_draw_round_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color);
void zui_fill_round_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color);
void zui_gradient_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                       uint32_t c0, uint32_t c1, int vertical);
void zui_draw_circle(zui_surface_t *s, int32_t cx, int32_t cy, int32_t r, uint32_t color);
void zui_fill_circle(zui_surface_t *s, int32_t cx, int32_t cy, int32_t r, uint32_t color);
void zui_blit(zui_surface_t *dst, int32_t dx, int32_t dy,
              const zui_surface_t *src, int32_t sx, int32_t sy, int32_t w, int32_t h);
void zui_stretch_blit(zui_surface_t *dst, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                      const zui_surface_t *src, int32_t sx, int32_t sy, int32_t sw, int32_t sh);

/* ── Metin (UTF-8, Türkçe harfler dahil: ç Ç ğ Ğ ı İ ö Ö ş Ş ü Ü) ─────── */
int32_t zui_text_width(const char *utf8);
uint32_t zui_utf8_next(const char **p);                       /* sıradaki harf; metin sonunda 0, bozuk baytta '?' */
int32_t zui_utf8_count(const char *utf8, int32_t bytes);      /* ilk bytes bayttaki harf sayısı */
const char *zui_utf8_skip(const char *utf8, int32_t n);       /* n harf ilerisi */
void zui_draw_glyph(zui_surface_t *s, int32_t x, int32_t y, uint32_t cp, uint32_t fg, uint32_t bg, int opaque);
void zui_draw_text(zui_surface_t *s, int32_t x, int32_t y, const char *utf8, uint32_t fg, uint32_t bg);
void zui_draw_text_over(zui_surface_t *s, int32_t x, int32_t y, const char *utf8, uint32_t fg);
void zui_draw_text_clipped(zui_surface_t *s, int32_t x, int32_t y, int32_t max_w,
                           const char *utf8, uint32_t fg, int opaque, uint32_t bg);

/* ── Resim (PNG 8-bit, JPEG ve BMP 24/32-bit, kullanıcı alanı) ────────────────── */
zui_surface_t *zui_image_create(int32_t w, int32_t h);
void           zui_image_destroy(zui_surface_t *img);
zui_surface_t *zui_image_shrink(const zui_surface_t *src, int32_t size);  /* size x size kopya */
zui_surface_t *zui_png_load(const char *path);
zui_surface_t *zui_png_load_mem(const uint8_t *data, uint32_t len);
zui_surface_t *zui_bmp_load(const char *path);
zui_surface_t *zui_bmp_load_mem(const uint8_t *data, uint32_t len);
zui_surface_t *zui_jpeg_load_mem(const uint8_t *data, uint32_t len);      /* bellek azsa küçültülmüş açar */
int            zui_png_save(const char *path, const zui_surface_t *s);     /* RGB; 0 | -1 (errno), yarım dosya kalmaz */
zui_surface_t *zui_image_load(const char *path);                          /* imzaya göre PNG/JPEG/BMP */
zui_surface_t *zui_image_load_mem(const uint8_t *data, uint32_t len);
void zui_image_draw(zui_surface_t *dst, int32_t x, int32_t y, const zui_surface_t *img);
void zui_image_draw_scaled(zui_surface_t *dst, int32_t x, int32_t y, int32_t w, int32_t h,
                           const zui_surface_t *img);

/* ── Pencere yardımcısı ─────────────────────────────────────────────────── */
typedef struct {
    int                   id;
    struct zx_win_surface map;
    zui_surface_t         surf;
    int32_t               mouse_x, mouse_y;
    uint32_t              mouse_btn;
} zui_window_t;

int  zui_win_open(zui_window_t *w, const char *title, int32_t x, int32_t y,
                  int32_t cw, int32_t ch, uint32_t flags, uint32_t layer);
void zui_win_close(zui_window_t *w);
int  zui_win_remap(zui_window_t *w);
void zui_win_present(zui_window_t *w);
void zui_win_present_rect(zui_window_t *w, int32_t x, int32_t y, int32_t rw, int32_t rh);
int  zui_win_poll(zui_window_t *w, struct zx_event *ev, int32_t timeout_ms);

/* Üst çubuktaki bir simgenin altında açılan panel: başlıksız, sağ üstte */
/* Panelin çıkış kodu: "Ayarlar'ı aç". Masaüstü açar: panel kendisi başlatsaydı Ayarlar panelin yetkisiyle sınırlı kalırdı */
#define ZUI_POPUP_SETTINGS 10
int  zui_popup_open(zui_window_t *w, const char *title, int32_t cw, int32_t ch);
int  zui_popup_dismissed(const zui_window_t *w, const struct zx_event *ev);   /* Esc, odak kaybı, dışına tık; ev NULL olabilir */

/* ── Bileşen durumları ──────────────────────────────────────────────────── */
#define ZUI_STATE_NORMAL   0x00
#define ZUI_STATE_HOVER    0x01
#define ZUI_STATE_PRESSED  0x02
#define ZUI_STATE_FOCUSED  0x04
#define ZUI_STATE_DISABLED 0x08

/* ── Temel widget'lar ───────────────────────────────────────────────────── */
int zui_pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h);
void zui_draw_panel(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int focused);
void zui_draw_scrollbar(zui_surface_t *s, int32_t x, int32_t y, int32_t h,
                        int32_t total, int32_t visible, int32_t offset);

/* Yatay ayar çubuğu: y, 6 piksellik izin üstüdür. zui_slider_at fare x'ini 0..max değere çevirir */
void     zui_draw_slider(zui_surface_t *s, int32_t x, int32_t y, int32_t w, uint32_t value, uint32_t max, int enabled);
uint32_t zui_slider_at(int32_t mx, int32_t x, int32_t w, uint32_t max);
/* 20x20 hoparlör; waves 0-2, -1: üstü çizili */
void     zui_draw_speaker(zui_surface_t *s, int32_t x, int32_t y, int waves, uint32_t color);

/* 14x12 "güvenle çıkar" simgesi: üçgen ve altında çizgi */
void     zui_draw_eject(zui_surface_t *s, int32_t x, int32_t y, uint32_t color);

/* Tek satırlık UTF-8 metni düzenler: harf ekleme, sol/sağ/Home/End, Backspace/Delete.
 * cap, sondaki '\0' dahil tampon boyu. Dönüş: 1 = değişti, 0 = tuş ilgisiz */
int zui_line_edit(char *text, int32_t cap, int32_t *len, int32_t *cur, const struct zx_event *ev);

#define ZUI_TEXTBOX_MAX 704    /* Aurora'nın en uzun adresi sığar */
typedef struct {
    int32_t  x, y, w, h;
    char     text[ZUI_TEXTBOX_MAX];
    int32_t  len;
    int32_t  cur;          /* imlecin bayt konumu */
    uint32_t state;
    const char *placeholder;
    int      secret;       /* parola: harfler yerine * çizilir */
} zui_textbox_t;

void zui_textbox_init(zui_textbox_t *tb, int32_t x, int32_t y, int32_t w, int32_t h,
                      const char *placeholder);
void zui_textbox_set(zui_textbox_t *tb, const char *text);
void zui_textbox_draw(zui_surface_t *s, const zui_textbox_t *tb);
/* Dönüş: 1 = değişti/yeniden çiz, 2 = Enter basıldı, 0 = etkisiz */
int  zui_textbox_event(zui_textbox_t *tb, const struct zx_event *ev);

/* ── Düğme ──────────────────────────────────────────────────────────────── */
typedef struct {
    int32_t     x, y, w, h;
    const char *label;
    uint32_t    state;
    int         id;
    int         accent; /* 1 = vurgu rengi, 0 = standart panel */
} zui_button_t;

void zui_button_init(zui_button_t *b, int id, int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *label, int accent);
void zui_button_draw(zui_surface_t *s, const zui_button_t *b);
/* Dönüş: 1 = tıklandı, -1 = görsel durum değişti (yeniden çiz), 0 = değişiklik yok */
int  zui_button_event(zui_button_t *b, const struct zx_event *ev);

/* ── Bağlam / açılır menü ───────────────────────────────────────────────── */
#define ZUI_MENU_MAX 16

typedef struct {
    int         id;
    const char *label;
    int         separator;
    int         disabled;
} zui_menu_item_t;

typedef struct {
    int             open;
    int32_t         x, y, w, h;
    int             count;
    int             hover;
    zui_menu_item_t items[ZUI_MENU_MAX];
} zui_menu_t;

void zui_menu_init(zui_menu_t *m);
void zui_menu_add(zui_menu_t *m, int id, const char *label, int disabled);
void zui_menu_add_sep(zui_menu_t *m);
void zui_menu_show(zui_menu_t *m, int32_t x, int32_t y, int32_t screen_w, int32_t screen_h);
void zui_menu_close(zui_menu_t *m);
void zui_menu_draw(zui_surface_t *s, const zui_menu_t *m);
/* Dönüş: >0 seçilen öğe id, -1 yeniden çiz (hover/kapanış), -2 dışarı tık (kapandı), 0 etkisiz */
int  zui_menu_event(zui_menu_t *m, const struct zx_event *ev);

/* ── Başlık çubuğu / araç çubuğu ────────────────────────────────────────── */
void zui_draw_titlebar(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                       const char *title, int focused, int show_buttons);
int  zui_titlebar_hit(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my);
/* Dönüş: 0=yok, 1=başlık alanı, 2=küçült, 3=büyüt, 4=kapat */

#endif /* _ZUI_H */
