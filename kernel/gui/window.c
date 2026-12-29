/* =============================================================================
 * ZeruX OS — Window Manager (Data Model / Logic Layer)
 * File: kernel/gui/window.c
 * =============================================================================
 */

#include "cpu.h"
#include "klog.h"
#include "window.h"
#include "theme.h"
#include "mouse.h"
#include "keyboard.h"
#include "serial.h"
#include "gfx2d.h"
#include "framebuffer.h"
#include "vmm.h"
#include "task.h"
#include "events.h"
#include "timer.h"
#include <stddef.h>

static window_t g_windows[WM_MAX_WINDOWS];
static int32_t  g_zorder[WM_MAX_WINDOWS]; /* slot indices, index 0 = bottom/back */
static uint32_t g_zcount = 0;

/* Pencere kenarından boyutlandırma eşiği (piksel) */
#define WM_RESIZE_EDGE 5

static void copy_title(char *dst, const char *src, size_t maxlen) {
    size_t i = 0;
    if (src) {
        for (; i < maxlen - 1 && src[i]; i++) dst[i] = src[i];
        while (i && src[i] && ((uint8_t)src[i] & 0xC0) == 0x80) i--;     /* sığmayan UTF-8 harfi yarım kalmasın */
    }
    dst[i] = '\0';
}

int32_t wm_chrome_h(const window_t *win) {
    if (!win) return WM_TITLEBAR_H;
    return (win->flags & ZX_WIN_FLAG_NO_CHROME) ? 0 : WM_TITLEBAR_H;
}

/* Programdan gelen konum x + w toplamını taşırmasın */
static int32_t clamp_coord(int32_t v) {
    return v < -8192 ? -8192 : (v > 8192 ? 8192 : v);
}

static uint32_t clamp_layer(uint32_t layer) {
    if (layer > ZX_WIN_LAYER_TASKBAR) return ZX_WIN_LAYER_NORMAL;
    return layer;
}

void wm_init(void) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        g_windows[i].id = -1;
        g_windows[i].content = NULL;
        g_windows[i].visible = false;
        g_windows[i].focused = false;
        g_windows[i].dirty = false;
        g_windows[i].maximized = false;
        g_windows[i].state = ZX_WIN_STATE_NORMAL;
        g_windows[i].flags = 0;
        g_windows[i].layer = ZX_WIN_LAYER_NORMAL;
        g_windows[i].min_w = WM_MIN_W;
        g_windows[i].min_h = WM_MIN_H;
        g_windows[i].is_user = false;
        g_windows[i].owner_pid = -1;
        g_windows[i].owner_pdir = NULL;
        g_windows[i].mapped_va = 0;
        g_windows[i].mapped_bytes = 0;
        g_windows[i].mapped_surf = NULL;
        g_windows[i].resize_req_w = 0;
        g_windows[i].resize_req_h = 0;
        g_windows[i].ev_head = 0;
        g_windows[i].ev_tail = 0;
        g_windows[i].ev_dropped = 0;
        g_windows[i].app_data = NULL;
        g_windows[i].on_destroy = NULL;
        g_windows[i].close_requested = false;
    }
    g_zcount = 0;
    kdbg("wm", "Window Manager initialized (max %d windows).", WM_MAX_WINDOWS);
}

static void zorder_remove_nl(int32_t id) {
    for (uint32_t i = 0; i < g_zcount; i++) {
        if (g_zorder[i] == id) {
            for (uint32_t j = i; j + 1 < g_zcount; j++) g_zorder[j] = g_zorder[j + 1];
            g_zcount--;
            break;
        }
    }
}

/* Katman sırasını koruyarak pencereyi kendi katmanının en üstüne taşır:
 *   DESKTOP (0) < NORMAL (1) < TASKBAR (2) */
static void zorder_raise_nl(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return;
    uint8_t my_layer = g_windows[id].layer;
    zorder_remove_nl(id);
    if (g_zcount >= WM_MAX_WINDOWS) return;

    uint32_t pos = g_zcount;
    for (uint32_t i = 0; i < g_zcount; i++) {
        if (g_windows[g_zorder[i]].layer > my_layer) {
            pos = i;
            break;
        }
    }
    for (uint32_t j = g_zcount; j > pos; j--) {
        g_zorder[j] = g_zorder[j - 1];
    }
    g_zorder[pos] = id;
    g_zcount++;
}

/* ── Olay kuyruğu (kilitli, asla beklemez) ──────────────────────────── */
static int32_t push_event_nl(window_t *win, const struct zx_event *ev) {
    if (!win || win->id == -1 || !ev) return -1;
    if (ev->type == ZX_EV_RESIZE) {      /* yalnızca son boyut önemli: bekleyeni güncelle */
        for (uint16_t p = win->ev_tail; p != win->ev_head; p = (uint16_t)((p + 1) % WM_EVENT_QUEUE_SIZE)) {
            if (win->ev_q[p].type == ZX_EV_RESIZE) {
                win->ev_q[p].x = ev->x;
                win->ev_q[p].y = ev->y;
                return 0;
            }
        }
    }
    uint16_t next = (uint16_t)((win->ev_head + 1) % WM_EVENT_QUEUE_SIZE);
    if (next == win->ev_tail) {
        /* Kuyruk dolu: önce en eski ZX_EV_MOUSE_MOVE olayını at */
        uint16_t cur = win->ev_tail;
        bool dropped = false;
        while (cur != win->ev_head) {
            if (win->ev_q[cur].type == ZX_EV_MOUSE_MOVE) {
                uint16_t p = cur;
                while (p != win->ev_tail) {
                    uint16_t prev = (uint16_t)((p + WM_EVENT_QUEUE_SIZE - 1) % WM_EVENT_QUEUE_SIZE);
                    win->ev_q[p] = win->ev_q[prev];
                    p = prev;
                }
                win->ev_tail = (uint16_t)((win->ev_tail + 1) % WM_EVENT_QUEUE_SIZE);
                win->ev_dropped++;
                dropped = true;
                break;
            }
            cur = (uint16_t)((cur + 1) % WM_EVENT_QUEUE_SIZE);
        }
        if (!dropped) {
            if (ev->type == ZX_EV_MOUSE_MOVE) {
                win->ev_dropped++;
                return -1;
            }
            /* Kritik olay (tuş/tık/kapat/boyut): en eski olayı feda et */
            win->ev_tail = (uint16_t)((win->ev_tail + 1) % WM_EVENT_QUEUE_SIZE);
            win->ev_dropped++;
        }
        next = (uint16_t)((win->ev_head + 1) % WM_EVENT_QUEUE_SIZE);
    }
    win->ev_q[win->ev_head] = *ev;
    win->ev_q[win->ev_head].win_id = win->id;
    win->ev_head = next;
    win_event_ready(win->id);
    return 0;
}

int32_t wm_push_event(int32_t id, const struct zx_event *ev) {
    if (id < 0 || id >= WM_MAX_WINDOWS || !ev) return -1;
    uint32_t fl = irq_save();
    int32_t r = push_event_nl(&g_windows[id], ev);
    irq_restore(fl);
    return r;
}

int32_t wm_pop_event(int32_t id, struct zx_event *out) {
    if (id < 0 || id >= WM_MAX_WINDOWS || !out) return -1;
    uint32_t fl = irq_save();
    window_t *win = &g_windows[id];
    if (win->id == -1) { irq_restore(fl); return -1; }
    if (win->ev_head == win->ev_tail) { irq_restore(fl); return 0; }
    *out = win->ev_q[win->ev_tail];
    if (out->type == ZX_EV_CLOSE) win->close_asked_ms = 0;     /* program yanıt veriyor */
    win->ev_tail = (uint16_t)((win->ev_tail + 1) % WM_EVENT_QUEUE_SIZE);
    irq_restore(fl);
    return 1;
}

uint32_t wm_get_dropped_events(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return 0;
    uint32_t fl = irq_save();
    uint32_t d = (g_windows[id].id != -1) ? g_windows[id].ev_dropped : 0;
    irq_restore(fl);
    return d;
}

static void push_focus_event_nl(window_t *w, bool gained) {
    if (!w || !w->is_user) return;
    struct zx_event ev = { 0 };
    ev.type = ZX_EV_FOCUS;
    ev.a = gained ? 1 : 0;
    push_event_nl(w, &ev);
}

/* Odağı değiştir. Başlık rengi değişen iki pencere de yeniden çizilir. */
/* Tam ekran pencere yalnızca odaktayken görev çubuğunun önündedir */
static void fullscreen_layer_nl(window_t *w, int32_t front) {
    if (!(w->flags & ZX_WIN_FLAG_FULLSCREEN)) return;
    w->layer = w->focused ? ZX_WIN_LAYER_TASKBAR : ZX_WIN_LAYER_NORMAL;
    zorder_raise_nl(w->id);
    if (!w->focused) zorder_raise_nl(front);         /* odağı alan, inenin üstünde kalsın */
}

static void set_focus_nl(int32_t id) {
    if (id >= 0 && (id >= WM_MAX_WINDOWS || g_windows[id].id == -1 ||
                    (g_windows[id].flags & ZX_WIN_FLAG_NO_FOCUS) ||
                    g_windows[id].state == ZX_WIN_STATE_MINIMIZED)) {
        id = -1;
    }
    for (int32_t i = 0; i < WM_MAX_WINDOWS; i++) {
        window_t *w = &g_windows[i];
        if (w->id == -1 || w->focused == (i == id)) continue;
        w->focused = (i == id);
        w->dirty   = true;
        push_focus_event_nl(w, w->focused);
        fullscreen_layer_nl(w, id);
    }
}

static int32_t find_top_focusable_nl(void) {
    for (int32_t i = (int32_t)g_zcount - 1; i >= 0; i--) {
        window_t *w = &g_windows[g_zorder[i]];
        if (w->id == -1 || !w->visible) continue;
        if (w->state == ZX_WIN_STATE_MINIMIZED) continue;
        if (w->flags & ZX_WIN_FLAG_NO_FOCUS) continue;
        return w->id;
    }
    return -1;
}

/* ── Paylaşılan yüzey eşlemesini kaldır (çerçevelere dokunmadan) ────── */
void wm_unmap_owner_surface(window_t *win) {
    if (!win) return;
    if (win->owner_pdir) {
        for (uint32_t off = 0; off < win->mapped_bytes; off += VMM_PAGE_SIZE) {
            vmm_unmap_page((page_directory_t *)win->owner_pdir, win->mapped_va + off);
        }
    }
    win->mapped_va = 0;
    win->mapped_bytes = 0;
    gfx_surface_t *old = win->mapped_surf;
    win->mapped_surf = NULL;
    if (old && old != win->content) surface_destroy(old);
}

static int32_t wm_create_common_nl(const char *title, int32_t x, int32_t y,
                                   int32_t cw, int32_t ch,
                                   uint32_t flags, uint32_t layer,
                                   bool is_user, int32_t owner_pid, void *owner_pdir) {
    if (flags & ZX_WIN_FLAG_FULLSCREEN) {
        gfx_surface_t *screen = fb_get_screen_surface();
        if (!screen) return -1;
        flags |= ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_RESIZE;
        x = y = 0;
        cw = (int32_t)screen->width;
        ch = (int32_t)screen->height;
    }
    if (cw <= 0 || ch <= 0 || cw > ZX_WIN_MAX_DIM || ch > ZX_WIN_MAX_DIM) return -1;

    int32_t chrome_h = (flags & ZX_WIN_FLAG_NO_CHROME) ? 0 : WM_TITLEBAR_H;
    if (ch > ZX_WIN_MAX_DIM - chrome_h) return -1;
    x = clamp_coord(x);
    y = clamp_coord(y);

    int32_t slot = -1;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_windows[i].id == -1) { slot = i; break; }
    }
    if (slot == -1) {
        kwarn("wm", "wm_create_window: table full.");
        return -1;
    }

    gfx_surface_t *content = is_user
        ? surface_create_shared((uint32_t)cw, (uint32_t)ch)
        : surface_create((uint32_t)cw, (uint32_t)ch);
    if (!content) {
        kdbg("wm", "wm_create_window: out of memory for content surface.");
        return -1;
    }
    surface_clear(content, THEME_BG);

    window_t *win = &g_windows[slot];
    win->id      = slot;
    win->x       = x;
    win->y       = y;
    win->w       = cw;
    win->h       = ch + chrome_h;
    win->min_w   = (flags & ZX_WIN_FLAG_NO_CHROME) ? 16 : WM_MIN_W;
    win->min_h   = (flags & ZX_WIN_FLAG_NO_CHROME) ? 16 : WM_MIN_H;
    win->content = content;
    win->visible = (flags & ZX_WIN_FLAG_HIDDEN) ? false : true;
    win->focused = false;
    win->dirty   = true;
    win->maximized = false;
    win->state   = ZX_WIN_STATE_NORMAL;
    win->flags   = flags;
    win->layer   = (uint8_t)clamp_layer(layer);
    win->orig_x  = x; win->orig_y = y; win->orig_w = win->w; win->orig_h = win->h;
    win->is_user = is_user;
    win->owner_pid = is_user ? owner_pid : -1;
    win->owner_pdir = is_user ? owner_pdir : NULL;
    win->mapped_va = 0;
    win->mapped_bytes = 0;
    win->mapped_surf = NULL;
    static uint32_t s_serial = 0;
    win->serial = ++s_serial & 0x00FFFFFFu;
    win->close_asked_ms = 0;
    win->resize_req_w = 0;
    win->resize_req_h = 0;
    win->ev_head = 0;
    win->ev_tail = 0;
    win->ev_dropped = 0;
    win->app_data   = NULL;
    win->on_destroy = NULL;
    win->close_requested = false;
    copy_title(win->title, title, WM_TITLE_MAXLEN);

    zorder_raise_nl(slot);
    if (win->visible && !(win->flags & ZX_WIN_FLAG_NO_FOCUS)) {
        set_focus_nl(slot);
    }

    kdbg("wm", "Created window '%s' id=%d at (%d,%d) %dx%d layer=%u user=%d",
         win->title, slot, x, y, win->w, win->h, (unsigned)win->layer, is_user ? 1 : 0);
    return slot;
}

int32_t wm_create_window_ex(const char *title, int32_t x, int32_t y, int32_t cw, int32_t ch,
                            uint32_t flags, uint32_t layer, bool is_user,
                            int32_t owner_pid, void *owner_pdir) {
    uint32_t fl = irq_save();
    int32_t id = wm_create_common_nl(title, x, y, cw, ch, flags, layer, is_user, owner_pid, owner_pdir);
    irq_restore(fl);
    return id;
}

/* Kernel uygulamaları için mevcut imza (w, h = bütün pencere boyutu) */
int32_t wm_create_window(const char *title, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (w <= 0 || h <= WM_TITLEBAR_H) return -1;
    uint32_t fl = irq_save();
    int32_t id = wm_create_common_nl(title, x, y, w, h - WM_TITLEBAR_H, 0, ZX_WIN_LAYER_NORMAL, false, -1, NULL);
    irq_restore(fl);
    return id;
}

void wm_destroy_window(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;

    uint32_t fl = irq_save();
    if (g_windows[id].id == -1) { irq_restore(fl); return; }
    window_t *win = &g_windows[id];
    wm_destroy_handler_t on_destroy = win->on_destroy;
    win->on_destroy = NULL;
    irq_restore(fl);

    if (on_destroy) on_destroy(win);

    fl = irq_save();
    if (win->id == -1) { irq_restore(fl); return; }
    kdbg("wm", "Destroyed window '%s' id=%d", win->title, id);

    /* Önce sahip süreçteki eşlemeyi kaldır, sonra belleği tek bir kez serbest bırak */
    wm_unmap_owner_surface(win);
    gfx_surface_t *old_content = win->content;
    win->content    = NULL;
    win->id         = -1;
    win->visible    = false;
    win->focused    = false;
    win->state      = ZX_WIN_STATE_NORMAL;
    win->flags      = 0;
    win->layer      = ZX_WIN_LAYER_NORMAL;
    win->is_user    = false;
    win->owner_pid  = -1;
    win->owner_pdir = NULL;
    win->resize_req_w = 0;
    win->resize_req_h = 0;
    win->ev_head    = 0;
    win->ev_tail    = 0;
    win->app_data   = NULL;
    win->close_requested = false;

    zorder_remove_nl(id);
    int32_t next_focus = find_top_focusable_nl();
    if (next_focus >= 0) set_focus_nl(next_focus);
    irq_restore(fl);

    if (old_content) surface_destroy(old_content);
}

void wm_release_owner_windows(int32_t owner_pid) {
    if (owner_pid < 0) return;
    uint32_t fl = irq_save();
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        window_t *w = &g_windows[i];
        if (w->id != -1 && w->is_user && w->owner_pid == owner_pid) {
            wm_unmap_owner_surface(w);
            w->owner_pdir = NULL;
            w->on_destroy = NULL;
            w->app_data = NULL;
            w->close_requested = true;
        }
    }
    irq_restore(fl);
}

static int32_t desktop_window(void) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        const window_t *w = &g_windows[i];
        if (w->id != -1 && w->is_user && w->visible && w->layer == ZX_WIN_LAYER_DESKTOP) return i;
    }
    return -1;
}

bool wm_has_user_layer(uint32_t layer) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        window_t *w = &g_windows[i];
        if (w->id != -1 && w->is_user && w->visible && w->layer == layer &&
            w->state != ZX_WIN_STATE_MINIMIZED) {
            return true;
        }
    }
    return false;
}

void wm_work_area(struct zx_rect *out) {
    gfx_surface_t *screen = fb_get_screen_surface();
    int32_t sh = screen ? (int32_t)screen->height : 768, top = 0, bottom = sh;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        const window_t *w = &g_windows[i];
        if (w->id == -1 || !w->visible || w->close_requested || w->layer != ZX_WIN_LAYER_TASKBAR ||
            !(w->flags & ZX_WIN_FLAG_NO_CHROME) || w->h > sh / 3 ||
            (screen && w->w < (int32_t)screen->width)) continue;       /* ekran boyu olmayan (dock) yüzer */
        if (w->y <= 0 && w->y + w->h > top)              top = w->y + w->h;
        else if (w->y + w->h >= sh && w->y < bottom)     bottom = w->y;
    }
    out->x = 0;
    out->y = top;
    out->w = screen ? (int32_t)screen->width : 1024;
    out->h = bottom - top;
}

static void clamp_window_pos_nl(window_t *win) {
    gfx_surface_t *screen = fb_get_screen_surface();
    if (!screen || !win || (win->flags & ZX_WIN_FLAG_NO_CHROME)) return;
    int32_t sw = (int32_t)screen->width;
    struct zx_rect area;
    wm_work_area(&area);
    int32_t min_y = area.y;
    int32_t max_y = area.y + area.h - WM_TITLEBAR_H;       /* başlık her zaman tutulabilsin */
    int32_t min_x = -win->w + 48;
    int32_t max_x = sw - 48;
    if (win->x < min_x) win->x = min_x;
    if (win->x > max_x) win->x = max_x;
    if (win->y < min_y) win->y = min_y;
    if (win->y > max_y) win->y = max_y;
}

void wm_resize_content(int32_t id, int32_t cw, int32_t ch) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    window_t *win = &g_windows[id];
    if (win->id == -1) return;

    int32_t chrome_h = wm_chrome_h(win);
    int32_t min_cw = win->min_w;
    int32_t min_ch = (win->min_h > chrome_h) ? (win->min_h - chrome_h) : 16;
    if (cw < min_cw) cw = min_cw;
    if (ch < min_ch) ch = min_ch;
    if (cw > ZX_WIN_MAX_DIM) cw = ZX_WIN_MAX_DIM;
    if (ch > ZX_WIN_MAX_DIM - chrome_h) ch = ZX_WIN_MAX_DIM - chrome_h;

    if (win->content && (int32_t)win->content->width == cw && (int32_t)win->content->height == ch) {
        return;
    }

    gfx_surface_t *new_content = win->is_user
        ? surface_create_shared((uint32_t)cw, (uint32_t)ch)
        : surface_create((uint32_t)cw, (uint32_t)ch);
    if (!new_content) return;
    surface_clear(new_content, THEME_BG);
    /* Program yeni boyuta çizene kadar eski görüntü dursun */
    if (win->is_user && win->content)
        gfx_blit(new_content, 0, 0, win->content, 0, 0,
                 (int32_t)win->content->width, (int32_t)win->content->height);

    uint32_t fl = irq_save();
    if (win->id == -1) { irq_restore(fl); surface_destroy(new_content); return; }
    /* Programda haritalı yüzeye dokunma: WIN_MAP çağrılınca serbest kalır (bkz. mapped_surf) */
    gfx_surface_t *old_content = win->content;
    if (old_content == win->mapped_surf) old_content = NULL;
    win->content = new_content;
    win->w = cw;
    win->h = ch + chrome_h;
    win->dirty = true;
    if (win->is_user) {
        struct zx_event ev = { 0 };
        ev.type = ZX_EV_RESIZE;
        ev.x = cw;
        ev.y = ch;
        push_event_nl(win, &ev);
    }
    irq_restore(fl);

    if (old_content) surface_destroy(old_content);
}

void wm_toggle_maximize(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return;
    window_t *win = &g_windows[id];
    if (win->flags & ZX_WIN_FLAG_NO_RESIZE) return;

    gfx_surface_t *screen = fb_get_screen_surface();
    if (!screen) return;

    int32_t chrome_h = wm_chrome_h(win);
    int32_t new_cw, new_ch;

    if (!win->maximized) {
        win->orig_x = win->x;
        win->orig_y = win->y;
        win->orig_w = win->w;
        win->orig_h = win->h;

        struct zx_rect area;
        wm_work_area(&area);
        win->x = 0;
        win->y = area.y;
        new_cw = area.w;
        new_ch = area.h - chrome_h;
        win->maximized = true;
        win->state = ZX_WIN_STATE_MAXIMIZED;
    } else {
        win->x = win->orig_x;
        win->y = win->orig_y;
        new_cw = win->orig_w;
        new_ch = win->orig_h - chrome_h;
        win->maximized = false;
        win->state = ZX_WIN_STATE_NORMAL;
    }

    win->visible = true;
    wm_resize_content(id, new_cw, new_ch);
    win->dirty = true;
}

void wm_ask_close(int32_t id) {
    window_t *win = wm_get_window(id);
    if (!win || win->close_asked_ms) return;
    struct zx_event ev = { 0 };
    ev.type = ZX_EV_CLOSE;
    wm_push_event(id, &ev);
    win->close_asked_ms = timer_get_uptime_ms() | 1u;
}

void wm_minimize_window(int32_t id, bool minimized) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    window_t *win = &g_windows[id];
    if (win->id == -1) { irq_restore(fl); return; }
    if (minimized) {
        win->state = ZX_WIN_STATE_MINIMIZED;
        win->visible = false;
        win->dirty = true;
        if (win->focused) {
            win->focused = false;
            push_focus_event_nl(win, false);
            int32_t next = find_top_focusable_nl();
            if (next >= 0) set_focus_nl(next);
        }
    } else {
        win->state = win->maximized ? ZX_WIN_STATE_MAXIMIZED : ZX_WIN_STATE_NORMAL;
        win->visible = true;
        zorder_raise_nl(id);
        if (!(win->flags & ZX_WIN_FLAG_NO_FOCUS)) set_focus_nl(id);
        win->dirty = true;
    }
    irq_restore(fl);
}

void wm_set_state(int32_t id, uint32_t state) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return;
    if (state == ZX_WIN_STATE_MINIMIZED) {
        wm_minimize_window(id, true);
    } else if (state == ZX_WIN_STATE_MAXIMIZED) {
        if (!g_windows[id].maximized) wm_toggle_maximize(id);
        else wm_minimize_window(id, false);
    } else {
        if (g_windows[id].maximized) wm_toggle_maximize(id);
        else wm_minimize_window(id, false);
    }
}

void wm_set_title(int32_t id, const char *title) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    if (g_windows[id].id != -1) {
        copy_title(g_windows[id].title, title, WM_TITLE_MAXLEN);
        g_windows[id].dirty = true;
    }
    irq_restore(fl);
}

void wm_set_min_size(int32_t id, int32_t min_w, int32_t min_h) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    if (g_windows[id].id != -1) {
        g_windows[id].min_w = (min_w < 16) ? 16 : min_w;
        g_windows[id].min_h = (min_h < 16) ? 16 : min_h;
    }
    irq_restore(fl);
}

void wm_set_layer(int32_t id, uint32_t layer) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    if (g_windows[id].id != -1) {
        g_windows[id].layer = (uint8_t)clamp_layer(layer);
        zorder_raise_nl(id);
        g_windows[id].dirty = true;
    }
    irq_restore(fl);
}

gfx_surface_t *wm_get_content_surface(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return NULL;
    return g_windows[id].content;
}

window_t *wm_get_window(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return NULL;
    return &g_windows[id];
}

void wm_mark_content_damage(int32_t id, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    window_t *win = &g_windows[id];
    if (win->id == -1 || !win->content) { irq_restore(fl); return; }
    gfx_surface_t *c = win->content;
    int32_t cw = (int32_t)c->width, ch = (int32_t)c->height;
    if (w <= 0 || h <= 0) { x = 0; y = 0; w = cw; h = ch; }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > cw) w = cw - x;
    if (y + h > ch) h = ch - y;
    if (w > 0 && h > 0) {
        if (!c->is_dirty) {
            c->dirty_x0 = x; c->dirty_y0 = y;
            c->dirty_x1 = x + w; c->dirty_y1 = y + h;
            c->is_dirty = true;
        } else {
            if (x < c->dirty_x0) c->dirty_x0 = x;
            if (y < c->dirty_y0) c->dirty_y0 = y;
            if (x + w > c->dirty_x1) c->dirty_x1 = x + w;
            if (y + h > c->dirty_y1) c->dirty_y1 = y + h;
        }
    }
    irq_restore(fl);
}

void wm_move_window(int32_t id, int32_t new_x, int32_t new_y) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    window_t *win = &g_windows[id];
    if (win->id == -1) { irq_restore(fl); return; }
    win->x = clamp_coord(new_x);
    win->y = clamp_coord(new_y);
    clamp_window_pos_nl(win);
    win->dirty = true;
    irq_restore(fl);
}

void wm_raise_window(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    if (g_windows[id].id != -1) {
        zorder_raise_nl(id);
        g_windows[id].dirty = true;
    }
    irq_restore(fl);
}

void wm_focus_window(int32_t id) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    if (g_windows[id].id != -1) {
        if (g_windows[id].state == ZX_WIN_STATE_MINIMIZED) {
            g_windows[id].state = g_windows[id].maximized ? ZX_WIN_STATE_MAXIMIZED : ZX_WIN_STATE_NORMAL;
            g_windows[id].visible = true;
        }
        zorder_raise_nl(id);
        set_focus_nl(id);
        g_windows[id].dirty = true;
    }
    irq_restore(fl);
}

/* Esc'i okumayan tam ekran program ekranı kilitlemesin: önceki Esc hâlâ kuyruktaysa pencere arkaya alınır */
bool wm_escape_fullscreen(int32_t id) {
    bool stuck = false;
    uint32_t fl = irq_save();
    window_t *w = wm_get_window(id);
    if (w && w->focused && (w->flags & ZX_WIN_FLAG_FULLSCREEN))
        for (uint16_t p = w->ev_tail; p != w->ev_head; p = (uint16_t)((p + 1) % WM_EVENT_QUEUE_SIZE))
            stuck |= w->ev_q[p].type == ZX_EV_KEY_DOWN && w->ev_q[p].a == ZX_KEY_ESC;
    if (stuck) set_focus_nl(-1);
    irq_restore(fl);
    return stuck;
}

void wm_show_window(int32_t id, bool visible) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    uint32_t fl = irq_save();
    if (g_windows[id].id != -1) {
        g_windows[id].visible = visible;
        if (!visible && g_windows[id].focused) {
            g_windows[id].focused = false;
            push_focus_event_nl(&g_windows[id], false);
            int32_t next = find_top_focusable_nl();
            if (next >= 0) set_focus_nl(next);
        }
        g_windows[id].dirty = true;
    }
    irq_restore(fl);
}

void wm_set_app_data(int32_t id, void *data) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return;
    g_windows[id].app_data = data;
}

void wm_set_destroy_handler(int32_t id, wm_destroy_handler_t handler) {
    if (id < 0 || id >= WM_MAX_WINDOWS || g_windows[id].id == -1) return;
    g_windows[id].on_destroy = handler;
}

int32_t wm_get_focused(void) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_windows[i].id != -1 && g_windows[i].focused) return i;
    }
    return -1;
}

int32_t wm_window_at(int32_t x, int32_t y) {
    for (int32_t i = (int32_t)g_zcount - 1; i >= 0; i--) {
        window_t *win = &g_windows[g_zorder[i]];
        if (!win->visible) continue;
        if (x >= win->x && x < win->x + win->w && y >= win->y && y < win->y + win->h) {
            return win->id;
        }
    }
    return -1;
}

uint32_t wm_get_zorder_count(void) {
    return g_zcount;
}

window_t *wm_get_window_by_zorder(uint32_t index) {
    if (index >= g_zcount) return NULL;
    return &g_windows[g_zorder[index]];
}

/* =============================================================================
 * Mouse interaction: click-to-focus, drag-by-titlebar, resize edges,
 * minimize/maximize/close buttons, rich user events (left/right/middle/wheel)
 * =============================================================================
 */
static int32_t g_dragging_id  = -1;
static int32_t g_drag_off_x   = 0;
static int32_t g_drag_off_y   = 0;
static int32_t g_resizing_id  = -1;
static uint8_t g_resize_mask  = 0; /* bit0=left, bit1=right, bit2=top, bit3=bottom */
static int32_t g_resize_sx    = 0, g_resize_sy = 0;
static int32_t g_resize_ox    = 0, g_resize_oy = 0, g_resize_ow = 0, g_resize_oh = 0;
static int32_t g_capture_id   = -1;
static bool    g_prev_left    = false;
static bool    g_prev_right   = false;
static bool    g_prev_middle  = false;
static int32_t g_prev_mx      = -1;
static int32_t g_prev_my      = -1;

static uint32_t current_mouse_buttons(void) {
    uint32_t b = 0;
    if (mouse_left_btn)   b |= ZX_BTN_LEFT;
    if (mouse_right_btn)  b |= ZX_BTN_RIGHT;
    if (mouse_middle_btn) b |= ZX_BTN_MIDDLE;
    return b;
}

int32_t wm_min_button_x(const window_t *win) {
    return win->x + win->w - ((win->flags & ZX_WIN_FLAG_NO_RESIZE) ? 2 : 3) * WM_TITLEBAR_H;
}

static uint8_t hit_resize_edges(const window_t *w, int32_t mx, int32_t my) {
    if (!w || (w->flags & ZX_WIN_FLAG_NO_RESIZE) || (w->flags & ZX_WIN_FLAG_NO_CHROME)) return 0;
    if (w->state != ZX_WIN_STATE_NORMAL) return 0;
    uint8_t m = 0;
    if (mx >= w->x && mx < w->x + WM_RESIZE_EDGE) m |= 1u;
    else if (mx >= w->x + w->w - WM_RESIZE_EDGE && mx < w->x + w->w) m |= 2u;
    if (my >= w->y && my < w->y + WM_RESIZE_EDGE) m |= 4u;
    else if (my >= w->y + w->h - WM_RESIZE_EDGE && my < w->y + w->h) m |= 8u;
    return m;
}

static void push_mouse_ev(int32_t id, uint32_t type, int32_t mx, int32_t my, int32_t btn_or_delta) {
    if (id < 0 || id >= WM_MAX_WINDOWS) return;
    window_t *w = &g_windows[id];
    if (w->id == -1 || !w->is_user) return;
    struct zx_event ev = { 0 };
    ev.type = type;
    ev.x = mx - w->x;
    ev.y = my - w->y - wm_chrome_h(w);
    ev.a = btn_or_delta;
    ev.b = (int32_t)current_mouse_buttons();
    ev.mods = keyboard_get_mods();
    wm_push_event(id, &ev);
}

void wm_update(void) {
    /* Bekleyen kapatma ve yeniden boyutlandırma isteklerini masaüstü bağlamında uygula */
    for (int32_t i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_windows[i].id == -1) continue;
        if (g_windows[i].close_requested) {
            if (g_dragging_id == i) g_dragging_id = -1;
            if (g_resizing_id == i) g_resizing_id = -1;
            if (g_capture_id == i)  g_capture_id = -1;
            wm_destroy_window(i);
            continue;
        }
        int32_t rw = g_windows[i].resize_req_w;
        int32_t rh = g_windows[i].resize_req_h;
        if (rw > 0 && rh > 0) {
            wm_resize_content(i, rw, rh);
            /* İsteyen bunun sıfırlanmasını bekler: iş bittikten sonra, arada yeni istek gelmediyse */
            uint32_t fl = irq_save();
            if (g_windows[i].resize_req_w == rw && g_windows[i].resize_req_h == rh) g_windows[i].resize_req_w = g_windows[i].resize_req_h = 0;
            irq_restore(fl);
        }
    }

    int32_t mx = mouse_x, my = mouse_y;
    bool left   = mouse_left_btn;
    bool right  = mouse_right_btn;
    bool middle = mouse_middle_btn;
    int32_t hit = wm_window_at(mx, my);

    /* Sol düğme yeni basıldı */
    if (left && !g_prev_left) {
        if (hit >= 0) {
            window_t *win = &g_windows[hit];
            int32_t chrome_h = wm_chrome_h(win);
            bool has_chrome = (chrome_h > 0);
            uint8_t edges = hit_resize_edges(win, mx, my);
            int32_t close_x0 = win->x + win->w - WM_TITLEBAR_H;
            int32_t max_x0   = close_x0 - WM_TITLEBAR_H;
            int32_t min_x0   = wm_min_button_x(win);
            bool on_titlebar = has_chrome && (my >= win->y && my < win->y + chrome_h);
            bool show_btns   = has_chrome && (win->w >= 3 * WM_TITLEBAR_H + 16);
            bool on_close    = on_titlebar && mx >= close_x0 && mx < win->x + win->w;
            bool on_max      = on_titlebar && !(win->flags & ZX_WIN_FLAG_NO_RESIZE) &&
                               mx >= max_x0 && mx < close_x0 && win->w >= 2 * WM_TITLEBAR_H + 16;
            bool on_min      = on_titlebar && show_btns && mx >= min_x0 && mx < min_x0 + WM_TITLEBAR_H;

            if (on_close) {
                uint32_t now = timer_get_uptime_ms();
                if (win->is_user && win->close_asked_ms && now - win->close_asked_ms > 3000u) {
                    /* Program ilk isteği 3 saniyedir okumadı: donmuş */
                    kwarn("wm", "'%s' (pid %d) not responding, killed", win->title, win->owner_pid);
                    task_kill(win->owner_pid);
                } else if (win->is_user) {
                    wm_ask_close(hit);
                } else {
                    wm_destroy_window(hit);
                }
                g_dragging_id = -1;
                g_resizing_id = -1;
                g_capture_id  = -1;
            } else if (on_max) {
                wm_focus_window(hit);
                wm_toggle_maximize(hit);
                g_dragging_id = -1;
                g_resizing_id = -1;
                g_capture_id  = -1;
            } else if (on_min) {
                wm_minimize_window(hit, true);
                g_dragging_id = -1;
                g_resizing_id = -1;
                g_capture_id  = -1;
            } else if (edges != 0) {
                if (!(win->flags & ZX_WIN_FLAG_NO_FOCUS)) wm_focus_window(hit);
                g_resizing_id = hit;
                g_resize_mask = edges;
                g_resize_sx = mx; g_resize_sy = my;
                g_resize_ox = win->x; g_resize_oy = win->y;
                g_resize_ow = win->w; g_resize_oh = win->h;
                g_dragging_id = -1;
                g_capture_id  = -1;
            } else {
                if (!(win->flags & ZX_WIN_FLAG_NO_FOCUS)) wm_focus_window(hit);
                if (on_titlebar) {
                    g_dragging_id = hit;
                    g_drag_off_x  = mx - win->x;
                    g_drag_off_y  = my - win->y;
                    g_capture_id  = -1;
                } else if (win->is_user) {
                    g_capture_id = hit;
                    push_mouse_ev(hit, ZX_EV_MOUSE_DOWN, mx, my, ZX_BTN_LEFT);
                }
            }
        }
    } else if (left && g_dragging_id >= 0 && g_windows[g_dragging_id].id != -1) {
        if (g_windows[g_dragging_id].state == ZX_WIN_STATE_NORMAL) {
            wm_move_window(g_dragging_id, mx - g_drag_off_x, my - g_drag_off_y);
        }
    } else if (left && g_resizing_id >= 0 && g_windows[g_resizing_id].id != -1) {
        window_t *rw = &g_windows[g_resizing_id];
        int32_t dx = mx - g_resize_sx;
        int32_t dy = my - g_resize_sy;
        int32_t nx = g_resize_ox, ny = g_resize_oy;
        int32_t nw = g_resize_ow, nh = g_resize_oh;
        if (g_resize_mask & 1u) { nx += dx; nw -= dx; }
        if (g_resize_mask & 2u) { nw += dx; }
        if (g_resize_mask & 4u) { ny += dy; nh -= dy; }
        if (g_resize_mask & 8u) { nh += dy; }
        if (nw < rw->min_w) { if (g_resize_mask & 1u) nx -= (rw->min_w - nw); nw = rw->min_w; }
        if (nh < rw->min_h) { if (g_resize_mask & 4u) ny -= (rw->min_h - nh); nh = rw->min_h; }
        int32_t chrome_h = wm_chrome_h(rw);
        if (nw != rw->w || nh != rw->h) {
            rw->x = nx;
            rw->y = ny;
            wm_resize_content(g_resizing_id, nw, nh - chrome_h);
        }
    } else if (!left && g_prev_left) {
        if (g_capture_id >= 0 && g_windows[g_capture_id].id != -1 && g_windows[g_capture_id].is_user) {
            push_mouse_ev(g_capture_id, ZX_EV_MOUSE_UP, mx, my, ZX_BTN_LEFT);
        }
        g_dragging_id = -1;
        g_resizing_id = -1;
        if (!right && !middle) g_capture_id = -1;
    }

    /* Sağ ve orta düğme geçişleri (kullanıcı pencerelerine) */
    int32_t target = (g_capture_id >= 0) ? g_capture_id : hit;
    if (right && !g_prev_right && target >= 0 && g_windows[target].is_user) {
        if (!(g_windows[target].flags & ZX_WIN_FLAG_NO_FOCUS)) wm_focus_window(target);
        g_capture_id = target;
        push_mouse_ev(target, ZX_EV_MOUSE_DOWN, mx, my, ZX_BTN_RIGHT);
    } else if (!right && g_prev_right && target >= 0 && g_windows[target].is_user) {
        push_mouse_ev(target, ZX_EV_MOUSE_UP, mx, my, ZX_BTN_RIGHT);
        if (!left && !middle) g_capture_id = -1;
    }

    if (middle && !g_prev_middle && target >= 0 && g_windows[target].is_user) {
        g_capture_id = target;
        push_mouse_ev(target, ZX_EV_MOUSE_DOWN, mx, my, ZX_BTN_MIDDLE);
    } else if (!middle && g_prev_middle && target >= 0 && g_windows[target].is_user) {
        push_mouse_ev(target, ZX_EV_MOUSE_UP, mx, my, ZX_BTN_MIDDLE);
        if (!left && !right) g_capture_id = -1;
    }

    /* Fare hareket olayı */
    if (mx != g_prev_mx || my != g_prev_my) {
        int32_t move_dst = (g_capture_id >= 0) ? g_capture_id : hit;
        if (move_dst >= 0 && g_windows[move_dst].id != -1 && g_windows[move_dst].is_user) {
            push_mouse_ev(move_dst, ZX_EV_MOUSE_MOVE, mx, my, 0);
        }
        g_prev_mx = mx;
        g_prev_my = my;
    }

    /* Fare tekerleği */
    int32_t wdelta = 0;
    uint32_t wfl = irq_save();
    wdelta = mouse_wheel_delta;
    mouse_wheel_delta = 0;
    irq_restore(wfl);
    if (wdelta != 0 && hit >= 0 && g_windows[hit].is_user) {
        push_mouse_ev(hit, ZX_EV_MOUSE_WHEEL, mx, my, wdelta);
    }

    g_prev_left   = left;
    g_prev_right  = right;
    g_prev_middle = middle;

    /* Tuşlar odaktaki pencereye gider; ekran görüntüsü tuşu her zaman masaüstünündür */
    int32_t focused = wm_get_focused();
    if (focused >= 0 && !g_windows[focused].is_user) focused = -1;
    kbd_event_t kev;
    while (keyboard_get_event(&kev)) {
        int32_t to = kev.code == ZX_KEY_PRTSC ? desktop_window() : focused;
        if (to < 0 || (kev.pressed && kev.code == ZX_KEY_ESC && wm_escape_fullscreen(to))) continue;
        struct zx_event ev = { 0 };
        ev.type = kev.pressed ? ZX_EV_KEY_DOWN : ZX_EV_KEY_UP;
        ev.a    = (int32_t)kev.code;
        ev.b    = (int32_t)kev.ch;
        ev.mods = kev.mods;
        wm_push_event(to, &ev);
    }
    while (keyboard_has_char()) keyboard_getchar();
}
