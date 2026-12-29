/* =============================================================================
 * ZeruX OS — libzui Temel Widget'lar (panel, scrollbar, textbox)
 * File: user_apps/libzui/widget.c
 * =============================================================================
 */
#include "zui.h"
#include "string.h"

int zui_pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

void zui_draw_panel(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int focused) {
    const zui_theme_t *t = zui_theme_get();
    zui_fill_round_rect(s, x, y, w, h, t->radius, t->panel);
    zui_draw_round_rect(s, x, y, w, h, t->radius, focused ? t->accent : t->border);
}

void zui_draw_scrollbar(zui_surface_t *s, int32_t x, int32_t y, int32_t h,
                        int32_t total, int32_t visible, int32_t offset) {
    const zui_theme_t *t = zui_theme_get();
    if (h <= 0) return;
    zui_fill_round_rect(s, x, y, 8, h, 3, t->bg_deep);
    if (total <= visible || total <= 0 || visible <= 0) return;
    int32_t thumb_h = (h * visible) / total;
    if (thumb_h < 20) thumb_h = 20;
    if (thumb_h > h) thumb_h = h;
    int32_t max_off = total - visible;
    if (offset < 0) offset = 0;
    if (offset > max_off) offset = max_off;
    int32_t thumb_y = y + ((h - thumb_h) * offset) / max_off;
    zui_fill_round_rect(s, x + 1, thumb_y, 6, thumb_h, 2, t->accent);
}

void zui_textbox_init(zui_textbox_t *tb, int32_t x, int32_t y, int32_t w, int32_t h,
                      const char *placeholder) {
    if (!tb) return;
    tb->x = x; tb->y = y; tb->w = w; tb->h = h;
    tb->text[0] = '\0';
    tb->len = tb->cur = 0;
    tb->state = ZUI_STATE_NORMAL;
    tb->placeholder = placeholder;
    tb->secret = 0;
}

void zui_textbox_set(zui_textbox_t *tb, const char *text) {
    if (!tb) return;
    tb->text[0] = '\0';
    tb->len = tb->cur = 0;
    if (!text) return;
    size_t l = strlen(text);
    if (l >= sizeof(tb->text)) l = sizeof(tb->text) - 1;
    memcpy(tb->text, text, l);
    tb->text[l] = '\0';
    tb->len = tb->cur = (int32_t)l;
}

void zui_textbox_draw(zui_surface_t *s, const zui_textbox_t *tb) {
    if (!s || !tb) return;
    const zui_theme_t *t = zui_theme_get();
    int focused = (tb->state & ZUI_STATE_FOCUSED) != 0;
    int disabled = (tb->state & ZUI_STATE_DISABLED) != 0;
    uint32_t bg = disabled ? t->bg : t->bg_deep;
    uint32_t br = disabled ? t->border : (focused ? t->accent_hi : ((tb->state & ZUI_STATE_HOVER) ? t->accent : t->border));

    zui_fill_round_rect(s, tb->x, tb->y, tb->w, tb->h, 4, bg);
    zui_draw_round_rect(s, tb->x, tb->y, tb->w, tb->h, 4, br);

    int32_t ty = tb->y + (tb->h - t->font_h) / 2;
    int32_t max_w = tb->w - 14;
    /* Metin kutudan uzunsa imlecin olduğu yer görünsün */
    int32_t col = zui_utf8_count(tb->text, tb->cur), fit = max_w / t->font_w;
    int32_t skip = focused && col > fit ? col - fit : 0;
    if (tb->len > 0) {
        char stars[ZUI_TEXTBOX_MAX];
        int32_t n = zui_utf8_count(tb->text, tb->len);
        for (int32_t i = 0; i < n; i++) stars[i] = '*';
        stars[n] = '\0';
        zui_draw_text_clipped(s, tb->x + 6, ty, max_w, zui_utf8_skip(tb->secret ? stars : tb->text, skip),
                              disabled ? t->text_dim : t->text, 0, bg);
    } else if (tb->placeholder) {
        zui_draw_text_clipped(s, tb->x + 6, ty, max_w, tb->placeholder, t->text_dim, 0, bg);
    }
    if (focused && !disabled) {
        zui_fill_rect(s, tb->x + 6 + (col - skip) * t->font_w, ty + 1, 2, t->font_h - 2, t->accent_hi);
    }
}

static int is_tail(char c) { return ((uint8_t)c & 0xC0) == 0x80; }      /* UTF-8 devam baytı */

int zui_line_edit(char *text, int32_t cap, int32_t *len, int32_t *cur, const struct zx_event *ev) {
    int32_t at = *cur, prev = at, next = at;
    if (prev > 0)    do prev--; while (prev > 0 && is_tail(text[prev]));
    if (next < *len) do next++; while (next < *len && is_tail(text[next]));

    int32_t from = at, to = at;                            /* silinecek aralık */
    if (ev->a == ZX_KEY_LEFT)       { *cur = prev; return prev != at; }
    else if (ev->a == ZX_KEY_RIGHT) { *cur = next; return next != at; }
    else if (ev->a == ZX_KEY_HOME)  { *cur = 0; return at != 0; }
    else if (ev->a == ZX_KEY_END)   { *cur = *len; return at != *len; }
    else if (ev->a == ZX_KEY_BACKSPACE) from = prev;
    else if (ev->a == ZX_KEY_DELETE)    to = next;
    else {
        uint32_t cp = (uint32_t)ev->b;
        if (cp < 32 || cp == 127 || cp > 0x7FF || (ev->mods & ZX_MOD_CTRL)) return 0;
        int32_t n = cp < 0x80 ? 1 : 2;
        if (*len + n >= cap) return 0;
        memmove(text + at + n, text + at, (size_t)(*len - at + 1));
        if (n == 1) text[at] = (char)cp;
        else { text[at] = (char)(0xC0 | (cp >> 6)); text[at + 1] = (char)(0x80 | (cp & 0x3F)); }
        *len += n;
        *cur = at + n;
        return 1;
    }
    if (from == to) return 0;
    memmove(text + from, text + to, (size_t)(*len - to + 1));
    *len -= to - from;
    *cur = from;
    return 1;
}

int zui_textbox_event(zui_textbox_t *tb, const struct zx_event *ev) {
    if (!tb || !ev || (tb->state & ZUI_STATE_DISABLED)) return 0;
    if (ev->type == ZX_EV_MOUSE_DOWN) {
        int inside = zui_pt_in(ev->x, ev->y, tb->x, tb->y, tb->w, tb->h);
        int was = (tb->state & ZUI_STATE_FOCUSED) != 0;
        if (inside) tb->state |= ZUI_STATE_FOCUSED;
        else tb->state &= ~ZUI_STATE_FOCUSED;
        return (inside != was) ? 1 : 0;
    }
    if (ev->type == ZX_EV_MOUSE_MOVE) {
        int inside = zui_pt_in(ev->x, ev->y, tb->x, tb->y, tb->w, tb->h);
        int was = (tb->state & ZUI_STATE_HOVER) != 0;
        if (inside) tb->state |= ZUI_STATE_HOVER;
        else tb->state &= ~ZUI_STATE_HOVER;
        return (inside != was) ? 1 : 0;
    }
    if (ev->type == ZX_EV_KEY_DOWN && (tb->state & ZUI_STATE_FOCUSED)) {
        if (ev->a == ZX_KEY_ENTER || ev->b == '\n' || ev->b == '\r') return 2;
        return zui_line_edit(tb->text, sizeof(tb->text), &tb->len, &tb->cur, ev);
    }
    return 0;
}

void zui_draw_slider(zui_surface_t *s, int32_t x, int32_t y, int32_t w, uint32_t value, uint32_t max, int enabled) {
    const zui_theme_t *t = zui_theme_get();
    int32_t at = (int32_t)((uint32_t)w * (value > max ? max : value) / max);
    zui_fill_round_rect(s, x, y, w, 6, 3, t->raised);
    if (at > 5) zui_fill_round_rect(s, x, y, at, 6, 3, enabled ? t->accent : t->border);
    zui_fill_circle(s, x + at, y + 3, 6, enabled ? t->accent_hi : t->text_dim);
}

uint32_t zui_slider_at(int32_t mx, int32_t x, int32_t w, uint32_t max) {
    return mx <= x ? 0 : mx >= x + w ? max : (uint32_t)(mx - x) * max / (uint32_t)w;
}

void zui_draw_eject(zui_surface_t *s, int32_t x, int32_t y, uint32_t color) {
    for (int32_t i = 0; i < 7; i++) zui_fill_rect(s, x + 6 - i, y + i, 2 + 2 * i, 1, color);
    zui_fill_rect(s, x, y + 9, 14, 2, color);
}

void zui_draw_speaker(zui_surface_t *s, int32_t x, int32_t y, int waves, uint32_t color) {
    zui_fill_rect(s, x + 1, y + 7, 4, 7, color);
    for (int32_t i = 0; i < 6; i++) zui_fill_rect(s, x + 5 + i, y + 7 - i, 1, 7 + 2 * i, color);
    for (int k = 0; k < waves; k++)
        for (int32_t r = 5 + 4 * k, dy = -r * 7 / 10; dy <= r * 7 / 10; dy++) {
            int32_t dx = r;
            while (dx * dx > r * r - dy * dy) dx--;
            zui_fill_rect(s, x + 9 + dx, y + 10 + dy, 2, 1, color);
        }
    if (waves < 0) for (int32_t i = 0; i < 2; i++) zui_draw_line(s, x + 1 + i, y + 18, x + 17 + i, y + 1, zui_theme_get()->error);
}
