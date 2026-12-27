/* =============================================================================
 * ZeruX OS — Compositor (Paint Layer)
 * File: kernel/gui/compositor.c
 * =============================================================================
 * Hasar takibi: her karede yalnızca değişen dikdörtgenler yeniden çizilir.
 *
 *   1. Taşınan, içeriği değişen veya kapanan pencerelerin eski ve yeni yerleri,
 *      saat ve seçim vurgusu bir hasar listesine eklenir (damage_add). Birbirine
 *      değen dikdörtgenler birleştirilir, uzak olanlar ayrı kalır: sağ alttaki
 *      bir animasyon, saatle aynı karede tüm ekranı yeniden çizdirmez.
 *   2. Her dikdörtgen için ekran o bölgeye kırpılır; duvar kağıdı, simgeler,
 *      pencereler (arkadan öne) ve görev çubuğu çizilir.
 *   3. Hiçbir şey değişmediyse tek piksele dokunulmaz.
 * =============================================================================
 */

#include "compositor.h"
#include "window.h"
#include "framebuffer.h"
#include "dirty_rect.h"
#include "gfx2d.h"
#include "png.h"
#include "desktop_ui.h"
#include "theme.h"
#include "cpu.h"
#include <stddef.h>
#include <stdbool.h>

static void paint_window(gfx_surface_t *screen, window_t *win) {
    if (!win->visible || win->state == ZX_WIN_STATE_MINIMIZED) return;

    int32_t chrome_h = wm_chrome_h(win);

    if (chrome_h > 0) {
        /* Başlık çubuğu */
        if (win->focused) {
            gfx_gradient_rect(screen, win->x, win->y, win->w, chrome_h, THEME_TITLE_TOP, THEME_TITLE_BOT, 1);
        } else {
            gfx_fill_rect(screen, win->x, win->y, win->w, chrome_h, THEME_PANEL);
        }
        char title[WM_TITLE_MAXLEN];
        gfx_fold_text(win->title, title, sizeof(title));
        gfx_draw_text_over(screen, win->x + 8, win->y + 4, title, win->focused ? THEME_WHITE : THEME_TEXT_DIM);

        /* Kapatma düğmesi (sağ üst kare) */
        int32_t close_x = win->x + win->w - WM_TITLEBAR_H;
        gfx_fill_rect(screen, close_x, win->y, WM_TITLEBAR_H, WM_TITLEBAR_H, THEME_CLOSE);
        gfx_draw_line(screen, close_x + 7, win->y + 7, close_x + WM_TITLEBAR_H - 7, win->y + WM_TITLEBAR_H - 7, THEME_WHITE);
        gfx_draw_line(screen, close_x + WM_TITLEBAR_H - 7, win->y + 7, close_x + 7, win->y + WM_TITLEBAR_H - 7, THEME_WHITE);

        /* Büyütme düğmesi */
        if (!(win->flags & ZX_WIN_FLAG_NO_RESIZE) && win->w >= 2 * WM_TITLEBAR_H + 16) {
            int32_t max_x = close_x - WM_TITLEBAR_H;
            gfx_fill_rect(screen, max_x, win->y, WM_TITLEBAR_H, WM_TITLEBAR_H, THEME_RAISED);
            gfx_draw_rect(screen, max_x + 7, win->y + 7, WM_TITLEBAR_H - 14, WM_TITLEBAR_H - 14, THEME_WHITE);
        }

        /* Küçültme düğmesi */
        if (win->w >= 3 * WM_TITLEBAR_H + 16) {
            int32_t min_x = close_x - 2 * WM_TITLEBAR_H;
            gfx_fill_rect(screen, min_x, win->y, WM_TITLEBAR_H, WM_TITLEBAR_H, THEME_PANEL);
            gfx_fill_rect(screen, min_x + 6, win->y + WM_TITLEBAR_H - 8, WM_TITLEBAR_H - 12, 2, THEME_TEXT);
        }
    }

    /* Client-area content, blitted straight from the window's own surface */
    if (win->content) {
        gfx_blit(screen, win->x, win->y + chrome_h,
                  win->content, 0, 0,
                  (int32_t)win->content->width, (int32_t)win->content->height);
    }

    /* Border around the whole window (chrome included) */
    if (chrome_h > 0) {
        gfx_draw_rect(screen, win->x, win->y, win->w, win->h, win->focused ? THEME_ACCENT : THEME_BORDER);
    }
}

/* ── Damage tracking state ────────────────────────────────────────────
 * One snapshot slot per window_t slot (window.h's ids ARE slot indices,
 * see window.c), so this stays trivially in sync with wm_create_window()/
 * wm_destroy_window() reusing slots -- no extra bookkeeping needed there. */
typedef struct {
    int32_t x, y, w, h;
    bool    visible;
} wm_snapshot_t;

static wm_snapshot_t g_prev[WM_MAX_WINDOWS];
static bool           g_have_prev[WM_MAX_WINDOWS];
static bool           g_first_frame = true;

static gfx_surface_t *g_desktop_bg = NULL;

uint32_t damage_add(dirty_rect_t *list, uint32_t n, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (w <= 0 || h <= 0) return n;
    dirty_rect_t r = { x, y, w, h };

    /* Değen her dikdörtgeni yut; büyüyen dikdörtgen yenilerine değebilir, baştan bak.
     * Liste doluysa sonuncuyla birleştir: fazla çizim olur ama eksik çizim olmaz. */
    for (uint32_t i = 0; i < n; ) {
        dirty_rect_t *o = &list[i];
        bool apart = r.x > o->x + o->w || o->x > r.x + r.w || r.y > o->y + o->h || o->y > r.y + r.h;
        if (apart && !(n == DAMAGE_MAX && i == n - 1)) { i++; continue; }
        int32_t x1 = r.x + r.w, y1 = r.y + r.h, ox1 = o->x + o->w, oy1 = o->y + o->h;
        if (o->x < r.x) r.x = o->x;
        if (o->y < r.y) r.y = o->y;
        r.w = (ox1 > x1 ? ox1 : x1) - r.x;
        r.h = (oy1 > y1 ? oy1 : y1) - r.y;
        *o = list[--n];
        i = 0;
    }
    list[n] = r;
    return n + 1;
}

/* Pencere dışı değişiklikler (simge seçimi gibi) bir sonraki karede çizilir */
static dirty_rect_t g_pending[DAMAGE_MAX];
static uint32_t     g_pending_n = 0;

void compositor_damage(int32_t x, int32_t y, int32_t w, int32_t h) {
    uint32_t fl = irq_save();
    g_pending_n = damage_add(g_pending, g_pending_n, x, y, w, h);
    irq_restore(fl);
}

/* Tek bir hasar dikdörtgenini baştan çiz */
static void repaint(gfx_surface_t *screen, const dirty_rect_t *r) {
    int32_t x1 = r->x + r->w, y1 = r->y + r->h;
    surface_set_clip(screen, r->x, r->y, r->w, r->h);

    bool has_user_desktop = wm_has_user_layer(ZX_WIN_LAYER_DESKTOP);
    bool has_user_taskbar = wm_has_user_layer(ZX_WIN_LAYER_TASKBAR);

    if (!has_user_desktop) {
        if (g_desktop_bg) {
            int32_t bx = ((int32_t)screen->width  - (int32_t)g_desktop_bg->width)  / 2;
            int32_t by = ((int32_t)screen->height - (int32_t)g_desktop_bg->height) / 2;
            if (bx > 0 || by > 0) gfx_fill_rect(screen, r->x, r->y, r->w, r->h, THEME_BG);
            gfx_blit(screen, bx, by, g_desktop_bg, 0, 0, (int32_t)g_desktop_bg->width, (int32_t)g_desktop_bg->height);
        } else {
            gfx_fill_rect(screen, r->x, r->y, r->w, r->h, THEME_BG);
        }
        desktop_ui_draw_bg(screen, r->x, r->y, x1, y1);
    }

    for (uint32_t i = 0; i < wm_get_zorder_count(); i++) {      /* arkadan öne */
        window_t *win = wm_get_window_by_zorder(i);
        if (win && win->visible && win->state != ZX_WIN_STATE_MINIMIZED &&
            win->x < x1 && win->x + win->w > r->x && win->y < y1 && win->y + win->h > r->y)
            paint_window(screen, win);
    }

    if (!has_user_taskbar) {
        desktop_ui_draw_fg(screen, r->x, r->y, x1, y1);
    }

    surface_reset_clip(screen);
    dirty_mark(r->x, r->y, r->w, r->h);
}

void compositor_compose(void) {
    gfx_surface_t *screen = fb_get_screen_surface();
    if (!screen) return; /* fb_init() hasn't run yet */

    dirty_rect_t dmg[DAMAGE_MAX];
    uint32_t n = 0;

    if (g_first_frame) {
        g_first_frame = false;
        desktop_ui_init();
        g_desktop_bg = png_load("/disk/fat0/wallpaper.png");
        n = damage_add(dmg, n, 0, 0, (int32_t)screen->width, (int32_t)screen->height);
    }

    static bool s_prev_ud = false, s_prev_ut = false;
    bool cur_ud = wm_has_user_layer(ZX_WIN_LAYER_DESKTOP);
    bool cur_ut = wm_has_user_layer(ZX_WIN_LAYER_TASKBAR);
    if (cur_ud != s_prev_ud || cur_ut != s_prev_ut) {
        s_prev_ud = cur_ud;
        s_prev_ut = cur_ut;
        n = damage_add(dmg, n, 0, 0, (int32_t)screen->width, (int32_t)screen->height);
    }

    uint32_t fl = irq_save();
    for (uint32_t i = 0; i < g_pending_n; i++)
        n = damage_add(dmg, n, g_pending[i].x, g_pending[i].y, g_pending[i].w, g_pending[i].h);
    g_pending_n = 0;
    irq_restore(fl);

    if (!wm_has_user_layer(ZX_WIN_LAYER_TASKBAR) && desktop_ui_bar_changed())
        n = damage_add(dmg, n, 0, 0, (int32_t)screen->width, TASKBAR_HEIGHT);

    /* Yeni, taşınan veya içeriği değişen pencereler. Bayraklar çizimden ÖNCE
     * temizlenir: çizim sürerken gelen değişiklik bir sonraki karede görülür. */
    bool seen[WM_MAX_WINDOWS] = { 0 };
    for (uint32_t i = 0; i < wm_get_zorder_count(); i++) {
        window_t *win = wm_get_window_by_zorder(i);
        if (!win) continue;
        wm_snapshot_t *p = &g_prev[win->id];
        bool had = g_have_prev[win->id];
        bool vis = win->visible && win->state != ZX_WIN_STATE_MINIMIZED;
        bool moved = !had || p->visible != vis || p->x != win->x || p->y != win->y || p->w != win->w || p->h != win->h;
        gfx_surface_t *c = win->content;
        int32_t chrome_h = wm_chrome_h(win);
        seen[win->id] = true;

        if (moved || win->dirty) {
            if (had && p->visible) n = damage_add(dmg, n, p->x, p->y, p->w, p->h);
            if (vis) n = damage_add(dmg, n, win->x, win->y, win->w, win->h);
        } else if (vis && c && c->is_dirty) {
            n = damage_add(dmg, n, win->x + c->dirty_x0, win->y + chrome_h + c->dirty_y0,
                           c->dirty_x1 - c->dirty_x0, c->dirty_y1 - c->dirty_y0);
        }
        win->dirty = false;
        if (c) c->is_dirty = false;

        p->x = win->x; p->y = win->y; p->w = win->w; p->h = win->h;
        p->visible = vis;
        g_have_prev[win->id] = true;
    }

    /* Kapanan pencerelerin eski yeri */
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_have_prev[i] && !seen[i]) {
            if (g_prev[i].visible) n = damage_add(dmg, n, g_prev[i].x, g_prev[i].y, g_prev[i].w, g_prev[i].h);
            g_have_prev[i] = false;
        }
    }

    for (uint32_t i = 0; i < n; i++) repaint(screen, &dmg[i]);
}
