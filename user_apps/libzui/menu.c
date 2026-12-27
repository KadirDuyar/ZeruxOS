/* =============================================================================
 * ZeruX OS — libzui Bağlam / Açılır Menü
 * File: user_apps/libzui/menu.c
 * =============================================================================
 */
#include "zui.h"
#include "string.h"

#define MENU_ITEM_H 24
#define MENU_SEP_H  8

void zui_menu_init(zui_menu_t *m) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->hover = -1;
}

void zui_menu_add(zui_menu_t *m, int id, const char *label, int disabled) {
    if (!m || m->count >= ZUI_MENU_MAX) return;
    zui_menu_item_t *it = &m->items[m->count++];
    it->id = id;
    it->label = label;
    it->separator = 0;
    it->disabled = disabled;
}

void zui_menu_add_sep(zui_menu_t *m) {
    if (!m || m->count >= ZUI_MENU_MAX) return;
    zui_menu_item_t *it = &m->items[m->count++];
    it->id = 0;
    it->label = 0;
    it->separator = 1;
    it->disabled = 1;
}

void zui_menu_show(zui_menu_t *m, int32_t x, int32_t y, int32_t sw, int32_t sh) {
    if (!m || m->count == 0) return;
    int32_t max_w = 120;
    int32_t h = 8;
    for (int i = 0; i < m->count; i++) {
        if (m->items[i].separator) { h += MENU_SEP_H; continue; }
        h += MENU_ITEM_H;
        int32_t tw = zui_text_width(m->items[i].label) + 28;
        if (tw > max_w) max_w = tw;
    }
    if (sw > 0 && x + max_w > sw) x = sw - max_w - 2;
    if (sh > 0 && y + h > sh) y = sh - h - 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    m->x = x; m->y = y; m->w = max_w; m->h = h;
    m->hover = -1;
    m->open = 1;
}

void zui_menu_close(zui_menu_t *m) {
    if (!m) return;
    m->open = 0;
    m->hover = -1;
}

static int menu_item_at(const zui_menu_t *m, int32_t mx, int32_t my) {
    if (!m->open || !zui_pt_in(mx, my, m->x, m->y, m->w, m->h)) return -1;
    int32_t cy = m->y + 4;
    for (int i = 0; i < m->count; i++) {
        int32_t ih = m->items[i].separator ? MENU_SEP_H : MENU_ITEM_H;
        if (my >= cy && my < cy + ih) return m->items[i].separator ? -1 : i;
        cy += ih;
    }
    return -1;
}

void zui_menu_draw(zui_surface_t *s, const zui_menu_t *m) {
    if (!s || !m || !m->open) return;
    const zui_theme_t *t = zui_theme_get();
    zui_fill_round_rect(s, m->x, m->y, m->w, m->h, 5, t->bg_deep);
    zui_draw_round_rect(s, m->x, m->y, m->w, m->h, 5, t->accent);

    int32_t cy = m->y + 4;
    for (int i = 0; i < m->count; i++) {
        const zui_menu_item_t *it = &m->items[i];
        if (it->separator) {
            zui_fill_rect(s, m->x + 8, cy + MENU_SEP_H / 2, m->w - 16, 1, t->border);
            cy += MENU_SEP_H;
            continue;
        }
        if (i == m->hover && !it->disabled) {
            zui_fill_round_rect(s, m->x + 4, cy + 1, m->w - 8, MENU_ITEM_H - 2, 3, t->raised);
        }
        uint32_t fg = it->disabled ? t->text_dim : ((i == m->hover) ? t->accent_hi : t->text);
        zui_draw_text_over(s, m->x + 12, cy + 4, it->label, fg);
        cy += MENU_ITEM_H;
    }
}

int zui_menu_event(zui_menu_t *m, const struct zx_event *ev) {
    if (!m || !m->open || !ev) return 0;
    if (ev->type == ZX_EV_MOUSE_MOVE) {
        int hi = menu_item_at(m, ev->x, ev->y);
        if (hi != m->hover) { m->hover = hi; return -1; }
        return 0;
    }
    if (ev->type == ZX_EV_MOUSE_DOWN) {
        int hi = menu_item_at(m, ev->x, ev->y);
        if (hi >= 0 && !m->items[hi].disabled) {
            int id = m->items[hi].id;
            zui_menu_close(m);
            return id;
        }
        if (!zui_pt_in(ev->x, ev->y, m->x, m->y, m->w, m->h)) {
            zui_menu_close(m);
            return -2;
        }
        return -1;
    }
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_ESC) { zui_menu_close(m); return -1; }
        if (ev->a == ZX_KEY_DOWN) {
            for (int k = 0; k < m->count; k++) {
                int n = (m->hover + 1 + k) % m->count;
                if (!m->items[n].separator && !m->items[n].disabled) { m->hover = n; return -1; }
            }
        }
        if (ev->a == ZX_KEY_UP) {
            for (int k = 0; k < m->count; k++) {
                int n = (m->hover + m->count - 1 - k) % m->count;
                if (!m->items[n].separator && !m->items[n].disabled) { m->hover = n; return -1; }
            }
        }
        if (ev->a == ZX_KEY_ENTER && m->hover >= 0 && !m->items[m->hover].disabled) {
            int id = m->items[m->hover].id;
            zui_menu_close(m);
            return id;
        }
    }
    return 0;
}
