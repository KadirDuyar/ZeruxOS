/* =============================================================================
 * ZeruX OS — libzui Başlık Çubuğu Yardımcıları
 * File: user_apps/libzui/titlebar.c
 * =============================================================================
 */
#include "zui.h"

void zui_draw_titlebar(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                       const char *title, int focused, int show_buttons) {
    if (!s || w <= 0 || h <= 0) return;
    const zui_theme_t *t = zui_theme_get();
    if (focused) zui_gradient_rect(s, x, y, w, h, t->title_top, t->title_bot, 1);
    else zui_fill_rect(s, x, y, w, h, t->panel);

    int32_t text_max = w - 16 - (show_buttons ? h * 3 : 0);
    if (title && text_max > 8) {
        zui_draw_text_clipped(s, x + 8, y + (h - t->font_h) / 2, text_max,
                              title, focused ? t->white : t->text_dim, 0, t->panel);
    }
    if (!show_buttons || w < h * 3 + 16) return;

    int32_t cx = x + w - h;
    zui_fill_rect(s, cx, y, h, h, t->close);
    zui_draw_line(s, cx + 7, y + 7, cx + h - 7, y + h - 7, t->white);
    zui_draw_line(s, cx + h - 7, y + 7, cx + 7, y + h - 7, t->white);

    int32_t mx = cx - h;
    zui_fill_rect(s, mx, y, h, h, t->raised);
    zui_draw_rect(s, mx + 7, y + 7, h - 14, h - 14, t->white);

    int32_t nx = mx - h;
    zui_fill_rect(s, nx, y, h, h, t->panel);
    zui_fill_rect(s, nx + 6, y + h - 8, h - 12, 2, t->text);
}

int zui_titlebar_hit(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my) {
    if (!zui_pt_in(mx, my, x, y, w, h)) return 0;
    if (w >= h * 3 + 16) {
        if (mx >= x + w - h) return 4;        /* kapat */
        if (mx >= x + w - h * 2) return 3;    /* büyüt */
        if (mx >= x + w - h * 3) return 2;    /* küçült */
    }
    return 1;                                  /* başlık alanı */
}
