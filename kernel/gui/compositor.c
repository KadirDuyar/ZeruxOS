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
 *   2. Her dikdörtgen için ekran o bölgeye kırpılır ve pencereler arkadan öne
 *      çizilir. Duvar kağıdı, simgeler, dock ve üst çubuk da birer penceredir
 *      (user_apps/apps/desktop); kernel yalnızca düz zemini bilir.
 *   3. Hiçbir şey değişmediyse tek piksele dokunulmaz.
 * =============================================================================
 */

#include "compositor.h"
#include "window.h"
#include "framebuffer.h"
#include "dirty_rect.h"
#include "vbe.h"
#include "gfx2d.h"
#include "timer.h"
#include "theme.h"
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
        gfx_draw_text_over(screen, win->x + 8, win->y + 4, win->title, win->focused ? THEME_WHITE : THEME_TEXT_DIM);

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
            int32_t min_x = wm_min_button_x(win);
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

/* Tek bir hasar dikdörtgenini baştan çiz */
static void repaint(gfx_surface_t *screen, const dirty_rect_t *r) {
    int32_t x1 = r->x + r->w, y1 = r->y + r->h;
    surface_set_clip(screen, r->x, r->y, r->w, r->h);

    /* En alttaki pencere (masaüstü) bölgeyi kaplıyorsa zemini boyamak boşa iş olur */
    window_t *base = wm_get_window_by_zorder(0);
    if (!base || !base->visible || base->state == ZX_WIN_STATE_MINIMIZED || base->layer != ZX_WIN_LAYER_DESKTOP ||
        base->x > r->x || base->y > r->y || base->x + base->w < x1 || base->y + base->h < y1)
        gfx_fill_rect(screen, r->x, r->y, r->w, r->h, THEME_BG);

    for (uint32_t i = 0; i < wm_get_zorder_count(); i++) {      /* arkadan öne */
        window_t *win = wm_get_window_by_zorder(i);
        if (win && win->visible && win->state != ZX_WIN_STATE_MINIMIZED &&
            win->x < x1 && win->x + win->w > r->x && win->y < y1 && win->y + win->h > r->y)
            paint_window(screen, win);
    }

    surface_reset_clip(screen);
    dirty_mark(r->x, r->y, r->w, r->h);
}

#define SPLASH_HOLD_MS 10000

static bool any_visible(void) {
    for (uint32_t i = 0; i < wm_get_zorder_count(); i++) {
        window_t *w = wm_get_window_by_zorder(i);
        if (w && w->visible) return true;
    }
    return false;
}

void compositor_repaint_all(void) { g_first_frame = true; }

void compositor_compose(void) {
    gfx_surface_t *screen = fb_get_screen_surface();
    if (!screen) return; /* fb_init() hasn't run yet */

    dirty_rect_t dmg[DAMAGE_MAX];
    uint32_t n = 0;

    if (g_first_frame) {
        /* Masaüstü programı hazır olana kadar açılış resmi kalsın; hiç gelmezse sonsuza dek beklenmez */
        static uint32_t s_since;
        if (!s_since) s_since = timer_get_uptime_ms() | 1u;
        if (!any_visible() && timer_get_uptime_ms() - s_since < SPLASH_HOLD_MS) return;
        g_first_frame = false;
        vbe_show_cursor(1);
        n = damage_add(dmg, n, 0, 0, (int32_t)screen->width, (int32_t)screen->height);
    }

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
