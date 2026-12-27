/* =============================================================================
 * ZeruX OS — libzui Düğme Bileşeni
 * File: user_apps/libzui/button.c
 * =============================================================================
 */
#include "zui.h"

void zui_button_init(zui_button_t *b, int id, int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *label, int accent) {
    if (!b) return;
    b->id = id;
    b->x = x; b->y = y; b->w = w; b->h = h;
    b->label = label;
    b->state = ZUI_STATE_NORMAL;
    b->accent = accent;
}

void zui_button_draw(zui_surface_t *s, const zui_button_t *b) {
    if (!s || !b) return;
    const zui_theme_t *t = zui_theme_get();
    uint32_t bg = b->accent ? t->accent : t->raised;
    uint32_t br = b->accent ? t->accent_hi : t->border;
    uint32_t fg = b->accent ? t->bg_deep : t->text;

    if (b->state & ZUI_STATE_DISABLED) {
        bg = t->panel;
        br = t->border;
        fg = t->text_dim;
    } else if (b->state & ZUI_STATE_PRESSED) {
        bg = b->accent ? t->title_top : t->bg_deep;
        br = t->accent_hi;
        fg = t->white;
    } else if (b->state & ZUI_STATE_HOVER) {
        bg = b->accent ? t->accent_hi : t->title_top;
        br = t->accent_hi;
        fg = b->accent ? t->bg_deep : t->white;
    } else if (b->state & ZUI_STATE_FOCUSED) {
        br = t->accent_hi;
    }

    zui_fill_round_rect(s, b->x, b->y, b->w, b->h, t->radius > 2 ? t->radius - 2 : 2, bg);
    zui_draw_round_rect(s, b->x, b->y, b->w, b->h, t->radius > 2 ? t->radius - 2 : 2, br);
    if (b->label) {
        int32_t tw = zui_text_width(b->label);
        int32_t tx = b->x + (b->w - tw) / 2;
        int32_t ty = b->y + (b->h - t->font_h) / 2 + ((b->state & ZUI_STATE_PRESSED) ? 1 : 0);
        zui_draw_text_over(s, tx, ty, b->label, fg);
    }
}

int zui_button_event(zui_button_t *b, const struct zx_event *ev) {
    if (!b || !ev || (b->state & ZUI_STATE_DISABLED)) return 0;
    uint32_t prev = b->state;
    int inside = zui_pt_in(ev->x, ev->y, b->x, b->y, b->w, b->h);

    if (ev->type == ZX_EV_MOUSE_MOVE) {
        if (inside) b->state |= ZUI_STATE_HOVER;
        else b->state &= ~(ZUI_STATE_HOVER | ZUI_STATE_PRESSED);
        return (b->state != prev) ? -1 : 0;
    }
    if (ev->type == ZX_EV_MOUSE_DOWN) {
        /* Başka yere tıklanınca odak gider; yoksa Enter eski düğmeyi yeniden çalıştırırdı */
        if (inside && ev->a == ZX_BTN_LEFT) b->state |= ZUI_STATE_PRESSED | ZUI_STATE_FOCUSED;
        else if (!inside) b->state &= ~ZUI_STATE_FOCUSED;
        return (b->state != prev) ? -1 : 0;
    }
    if (ev->type == ZX_EV_MOUSE_UP && ev->a == ZX_BTN_LEFT) {
        int was_pressed = (b->state & ZUI_STATE_PRESSED) != 0;
        b->state &= ~ZUI_STATE_PRESSED;
        if (was_pressed && inside) return 1;
        return (b->state != prev) ? -1 : 0;
    }
    if (ev->type == ZX_EV_KEY_DOWN && (b->state & ZUI_STATE_FOCUSED)) {
        if (ev->a == ZX_KEY_ENTER || ev->b == ' ') return 1;
    }
    return 0;
}
