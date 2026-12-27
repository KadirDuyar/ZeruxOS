/* =============================================================================
 * ZeruX OS — Masaüstü simgeleri ve görev çubuğu
 * File: kernel/gui/desktop_ui.c
 * =============================================================================
 */

#include "desktop_ui.h"
#include "compositor.h"
#include "theme.h"
#include "framebuffer.h"
#include "gfx2d.h"
#include "png.h"
#include "rtc.h"
#include "net.h"
#include "window.h"
#include "ports.h"
#include "shell_cmd.h"
#include "elf.h"
#include "klog.h"
#include "timer.h"
#include "libc.h"
#include "mouse.h"
#include <stddef.h>

/* ── Layout constants ──────────────────────────────── */
#define ICON_SIZE     64
#define ICON_STRIDE   96    /* vertical spacing between desktop icons */

static gfx_surface_t *g_icon_restart   = NULL;
static gfx_surface_t *g_icon_shutdown  = NULL;
static gfx_surface_t *g_icon_net       = NULL;
static gfx_surface_t *g_icon_net_off   = NULL;   /* sönük kopya */
static gfx_surface_t *g_logo           = NULL;

static bool     g_icons_loaded = false;

/* Masaüstü simge seçimi / çift tık durumu */
#define DESKTOP_ICON_COUNT   6
#define DOUBLE_CLICK_MS      500
static int32_t  g_selected_icon   = -1;
static uint32_t g_last_click_ms   = 0;
static int32_t  g_last_click_icon = -1;

/* Masaüstündeki uygulamalar, simge sırasıyla. title: açık pencereyi tanımak için. */
static const struct { const char *label, *title, *elf, *icon; } g_apps[DESKTOP_ICON_COUNT] = {
    { "Tarayici",  "Aurora",                 "/disk/fat0/bin/aurora.elf",   "/disk/fat0/aurora.png" },
    { "Dosyalar",  "Dosya Gezgini",          "/disk/fat0/bin/explorer.elf", "/disk/fat0/explorer.png" },
    { "Terminal",  "Terminal",               "/disk/fat0/bin/terminal.elf", "/disk/fat0/terminal.png" },
    { "Guvenlik",  "ZeruX Güvenlik Duvarı",  "/disk/fat0/bin/firewall.elf", "/disk/fat0/firewall.png" },
    { "Gorevler",  "ZeruX Görev Yöneticisi", "/disk/fat0/bin/taskmgr.elf",  "/disk/fat0/taskmgr.png" },
    { "Resimler",  "Resim Görüntüleyici",    "/disk/fat0/bin/resim.elf",    "/disk/fat0/resim.png" },
};
static gfx_surface_t *g_icon[DESKTOP_ICON_COUNT];      /* 64x64, masaüstü   */
static gfx_surface_t *g_small[DESKTOP_ICON_COUNT];     /* 20x20, görev çubuğu */

/* Simgeyi alan ortalamasıyla küçültür (en yakın piksel 64'ten 20'ye inerken kenarları bozar) */
static gfx_surface_t *shrink_icon(const gfx_surface_t *src, uint32_t size) {
    gfx_surface_t *d = src ? surface_create(size, size) : NULL;
    if (!d) return NULL;
    for (uint32_t y = 0; y < size; y++) {
        for (uint32_t x = 0; x < size; x++) {
            uint32_t a = 0, r = 0, g = 0, b = 0, cnt = 0;
            uint32_t y0 = y * src->height / size, y1 = (y + 1) * src->height / size;
            uint32_t x0 = x * src->width / size,  x1 = (x + 1) * src->width / size;
            if (y1 == y0) y1++;
            if (x1 == x0) x1++;
            for (uint32_t sy = y0; sy < y1 && sy < src->height; sy++) {
                for (uint32_t sx = x0; sx < x1 && sx < src->width; sx++) {
                    uint32_t p = src->pixels[sy * src->pitch + sx], pa = p >> 24;
                    a += pa;
                    r += ((p >> 16) & 0xFF) * pa;
                    g += ((p >> 8) & 0xFF) * pa;
                    b += (p & 0xFF) * pa;
                    cnt++;
                }
            }
            d->pixels[y * d->pitch + x] = a ? ((a / cnt) << 24) | ((r / a) << 16) | ((g / a) << 8) | (b / a) : 0;
        }
    }
    return d;
}

/* ── Init ─────────────────────────────────────────────── */
void desktop_ui_init(void) {
    if (g_icons_loaded) return;
    g_icons_loaded = true;
    for (int i = 0; i < DESKTOP_ICON_COUNT; i++) {
        g_icon[i]  = png_load(g_apps[i].icon);
        g_small[i] = shrink_icon(g_icon[i], 20);
    }
    gfx_surface_t *net = png_load("/disk/fat0/ag.png");
    g_icon_net     = shrink_icon(net, 20);
    g_icon_net_off = shrink_icon(net, 20);
    surface_destroy(net);
    for (uint32_t i = 0; g_icon_net_off && i < 20u * 20u; i++)
        g_icon_net_off->pixels[i] = (g_icon_net_off->pixels[i] & 0xFF000000u) | THEME_BORDER;
    g_icon_restart  = png_load("/disk/fat0/restart.png");
    g_icon_shutdown = png_load("/disk/fat0/shutdown.png");
    g_logo          = png_load("/disk/fat0/logo.png");
}

/* ── Draw one desktop icon + label ───────────────────── */
static void draw_icon(gfx_surface_t *screen, gfx_surface_t *icon,
                      int32_t x, int32_t y, const char *label) {
    /* Icon */
    if (icon) {
        gfx_stretch_blit(screen, x, y, ICON_SIZE, ICON_SIZE,
                         icon, 0, 0, icon->width, icon->height);
    } else {
        /* PNG yüklenemedi: tema renginde kutu + adın ilk iki harfi */
        char badge[3] = { label[0], label[0] ? label[1] : '\0', '\0' };
        gfx_fill_round_rect(screen, x, y, ICON_SIZE, ICON_SIZE, 12, THEME_PANEL);
        gfx_draw_round_rect(screen, x, y, ICON_SIZE, ICON_SIZE, 12, THEME_ACCENT);
        gfx_draw_text(screen, x + (ICON_SIZE - 16) / 2, y + 24, badge, THEME_WHITE, THEME_PANEL);
    }
    /* Label — centred under icon */
    int llen = 0; while (label[llen]) llen++;
    int32_t tx = x + (ICON_SIZE - llen * 8) / 2;
    if (tx < x) tx = x;
    gfx_draw_text_over(screen, tx + 1, y + ICON_SIZE + 5, label, THEME_BLACK);   /* gölge */
    gfx_draw_text_over(screen, tx,     y + ICON_SIZE + 4, label, THEME_TEXT);
}

/* Called during compositor's background phase */
void desktop_ui_draw_bg(gfx_surface_t *screen,
                        int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1) {
    (void)dy0; (void)dx1; (void)dy1;
    int32_t ix = 30;
    if (dx0 >= ix + ICON_SIZE + 32) return;      /* hasar simge sütununa değmiyor */
    int32_t iy = TASKBAR_HEIGHT + 24;

    /* Seçili simge vurgusu (tek tık = seç, çift tık = aç) */
    if (g_selected_icon >= 0) {
        int32_t sy = iy + g_selected_icon * ICON_STRIDE;
        gfx_draw_round_rect(screen, ix - 6, sy - 6, ICON_SIZE + 12, ICON_SIZE + 28, 8, THEME_ACCENT);
    }

    for (int32_t i = 0; i < DESKTOP_ICON_COUNT; i++)
        draw_icon(screen, g_icon[i], ix, iy + i * ICON_STRIDE, g_apps[i].label);
}

/* ── Görev çubuğu: yerleşim ────────────────────────────────────────────── */
/* Çizim ve tıklama aynı hesabı kullanır:
 * [logo ZeruX OS] | [açık pencereler ...]     ağ simgesi | saat/tarih | yeniden başlat | kapat */
#define BAR_BTN_Y    4
#define BAR_BTN_H    28
#define BAR_WIN_X0   128
#define BAR_WIN_MAX  168                 /* bir pencere düğmesinin en büyük genişliği */
#define BAR_CLOCK_W  96
#define BAR_NET_W    40
#define ARM_MS       3000                /* kapatma ikinci tıkı bu süre içinde bekler */

enum { HIT_NONE = -1, HIT_LOGO = 100, HIT_NET, HIT_RESTART, HIT_SHUTDOWN };      /* 0..15: pencere düğmesi */

static int32_t bar_off_x(int32_t sw)   { return sw - 36; }
static int32_t bar_rst_x(int32_t sw)   { return sw - 70; }
static int32_t bar_clock_x(int32_t sw) { return bar_rst_x(sw) - 6 - BAR_CLOCK_W; }
static int32_t bar_net_x(int32_t sw)   { return bar_clock_x(sw) - BAR_NET_W; }

/* n düğmeden i. sinin yeri: az pencerede geniş, çok pencerede hepsi sığacak kadar dar */
static int32_t bar_button_x(int32_t sw, uint32_t i, uint32_t n, int32_t *w) {
    int32_t each = n ? (bar_net_x(sw) - 8 - BAR_WIN_X0) / (int32_t)n : BAR_WIN_MAX;
    if (each > BAR_WIN_MAX) each = BAR_WIN_MAX;
    *w = each - 4;
    return BAR_WIN_X0 + (int32_t)i * each;
}

/* Çubukta gösterilecek pencereler, açılış sırasıyla (öne gelince yer değiştirmezler) */
static uint32_t bar_windows(int32_t ids[WM_MAX_WINDOWS]) {
    uint32_t n = 0;
    for (int32_t id = 0; id < WM_MAX_WINDOWS; id++) {
        window_t *w = wm_get_window(id);
        if (!w || w->close_requested || w->layer != ZX_WIN_LAYER_NORMAL) continue;
        if (w->flags & ZX_WIN_FLAG_NO_CHROME) continue;              /* açılır paneller */
        if (!w->visible && w->state != ZX_WIN_STATE_MINIMIZED) continue;
        uint32_t p = n++;
        for (; p > 0 && wm_get_window(ids[p - 1])->serial > w->serial; p--) ids[p] = ids[p - 1];
        ids[p] = id;
    }
    return n;
}

static int32_t bar_hit(int32_t sw, uint32_t n, int32_t x, int32_t y) {
    if (y < 0 || y >= TASKBAR_HEIGHT) return HIT_NONE;
    if (x >= bar_off_x(sw)) return HIT_SHUTDOWN;
    if (x >= bar_rst_x(sw)) return HIT_RESTART;
    if (x >= bar_net_x(sw) && x < bar_clock_x(sw)) return HIT_NET;
    if (x < BAR_WIN_X0 - 8) return HIT_LOGO;
    for (uint32_t i = 0; i < n; i++) {
        int32_t w, bx = bar_button_x(sw, i, n, &w);
        if (x >= bx && x < bx + w) return (int32_t)i;
    }
    return HIT_NONE;
}

bool desktop_ui_window_button(int32_t win_id, int32_t *x, int32_t *w) {
    gfx_surface_t *screen = fb_get_screen_surface();
    int32_t ids[WM_MAX_WINDOWS];
    uint32_t n = bar_windows(ids);
    for (uint32_t i = 0; i < n; i++)
        if (ids[i] == win_id) { *x = bar_button_x(screen ? (int32_t)screen->width : 1024, i, n, w); return true; }
    return false;
}

/* ── Görev çubuğu: çizim ───────────────────────────────────────────────── */

static int32_t  g_armed = HIT_NONE;      /* onay bekleyen kapat / yeniden başlat */
static uint32_t g_armed_ms;

/* Pencere başlığı bir uygulamanın adıyla bitiyorsa numarası ("logo.png - Resim Görüntüleyici") */
static int32_t title_app(const char *title) {
    uint32_t tl = (uint32_t)kstrlen(title);
    for (int32_t a = 0; a < DESKTOP_ICON_COUNT; a++) {
        uint32_t al = (uint32_t)kstrlen(g_apps[a].title);
        if (al <= tl && !kstrcmp(title + tl - al, g_apps[a].title)) return a;
    }
    return -1;
}

static int32_t mouse_hit(int32_t sw) {
    int32_t ids[WM_MAX_WINDOWS];
    return bar_hit(sw, bar_windows(ids), mouse_x, mouse_y);
}

bool desktop_ui_bar_changed(void) {
    static uint32_t s_last;
    gfx_surface_t *screen = fb_get_screen_surface();
    if (!screen) return false;
    if (g_armed != HIT_NONE && timer_get_uptime_ms() - g_armed_ms > ARM_MS) g_armed = HIT_NONE;

    rtc_time_t t;
    rtc_read_time(&t);
    int32_t ids[WM_MAX_WINDOWS];
    uint32_t h = 2166136261u, n = bar_windows(ids);          /* FNV-1a: görünen her şeyin özeti */
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
    MIX(t.second);
    MIX(net_is_up());
    MIX(g_armed);
    MIX(mouse_hit((int32_t)screen->width));
    for (uint32_t i = 0; i < n; i++) {
        window_t *w = wm_get_window(ids[i]);
        MIX(w->serial);
        MIX(w->state * 2u + (w->focused ? 1u : 0u));
        for (const char *c = w->title; *c; c++) MIX((uint8_t)*c);
    }
#undef MIX
    bool changed = h != s_last;
    s_last = h;
    return changed;
}

static void draw_bar_window(gfx_surface_t *screen, const window_t *win, int32_t x, int32_t w, bool hover) {
    bool small = win->state == ZX_WIN_STATE_MINIMIZED;
    uint32_t back = win->focused ? THEME_RAISED : small ? THEME_BG_DEEP : THEME_PANEL;
    gfx_fill_round_rect(screen, x, BAR_BTN_Y, w, BAR_BTN_H, 4, back);
    if (hover) gfx_draw_round_rect(screen, x, BAR_BTN_Y, w, BAR_BTN_H, 4, THEME_ACCENT);
    if (win->focused)  gfx_fill_rect(screen, x + 6, TASKBAR_HEIGHT - 5, w - 12, 2, THEME_ACCENT_HI);
    else if (!small)   gfx_fill_rect(screen, x + w / 2 - 6, TASKBAR_HEIGHT - 5, 12, 2, THEME_BORDER);

    int32_t app = title_app(win->title), tx = x + 6;
    if (app >= 0 && g_small[app]) {
        gfx_stretch_blit(screen, w < 32 ? x + (w - 20) / 2 : tx, BAR_BTN_Y + 3, 20, 20, g_small[app], 0, 0, 20, 20);
        tx += 26;
    }
    char text[WM_TITLE_MAXLEN];
    gfx_fold_text(win->title, text, sizeof(text));
    int32_t fit = (x + w - 6 - tx) / 8;
    if (fit < 1) return;
    if (fit < (int32_t)kstrlen(text)) {
        text[fit] = '\0';
        if (fit > 4) text[fit - 1] = text[fit - 2] = '.';
    }
    gfx_draw_text_over(screen, tx, BAR_BTN_Y + 5, text, win->focused ? THEME_WHITE : small ? THEME_TEXT_DIM : THEME_TEXT);
}

static void draw_power(gfx_surface_t *screen, int32_t x, gfx_surface_t *icon, const char *letter, int32_t code, int32_t hover) {
    if (g_armed == code)    gfx_fill_round_rect(screen, x, BAR_BTN_Y, 30, BAR_BTN_H, 4, THEME_CLOSE);
    else if (hover == code) gfx_fill_round_rect(screen, x, BAR_BTN_Y, 30, BAR_BTN_H, 4, THEME_RAISED);
    if (icon) gfx_stretch_blit(screen, x + 5, BAR_BTN_Y + 4, 20, 20, icon, 0, 0, icon->width, icon->height);
    else      gfx_draw_text_over(screen, x + 11, BAR_BTN_Y + 6, letter, THEME_ERROR);
}

/* Bütün pencerelerden sonra çizilir: her zaman üstte */
void desktop_ui_draw_fg(gfx_surface_t *screen,
                        int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1) {
    (void)dx0; (void)dx1; (void)dy1;
    if (dy0 >= TASKBAR_HEIGHT) return;           /* hasar görev çubuğuna değmiyor */
    int32_t sw = (int32_t)screen->width, ids[WM_MAX_WINDOWS];
    uint32_t n = bar_windows(ids);
    int32_t hover = bar_hit(sw, n, mouse_x, mouse_y);
    char s[24];

    gfx_fill_rect(screen, 0, 0, sw, TASKBAR_HEIGHT, THEME_BG_DEEP);
    gfx_fill_rect(screen, 0, TASKBAR_HEIGHT - 1, sw, 1, THEME_BORDER);

    if (hover == HIT_LOGO) gfx_fill_round_rect(screen, 4, 3, BAR_WIN_X0 - 14, 30, 4, THEME_PANEL);
    if (g_logo) gfx_stretch_blit(screen, 8, 4, 28, 28, g_logo, 0, 0, g_logo->width, g_logo->height);
    gfx_draw_text_over(screen, 44, 10, "ZeruX OS", THEME_ACCENT_HI);
    gfx_fill_rect(screen, BAR_WIN_X0 - 7, 8, 1, 20, THEME_BORDER);

    for (uint32_t i = 0; i < n; i++) {
        int32_t w, x = bar_button_x(sw, i, n, &w);
        draw_bar_window(screen, wm_get_window(ids[i]), x, w, hover == (int32_t)i);
    }

    /* Ağ simgesi: bağlantı yokken sönük ve üstü çizili */
    int32_t nx = bar_net_x(sw), gx = nx + (BAR_NET_W - 20) / 2, gy = 8;
    bool up = net_is_up();
    gfx_surface_t *net = up ? g_icon_net : g_icon_net_off;
    if (hover == HIT_NET) gfx_fill_round_rect(screen, nx + 4, BAR_BTN_Y, BAR_NET_W - 8, BAR_BTN_H, 4, THEME_RAISED);
    if (net) gfx_stretch_blit(screen, gx, gy, 20, 20, net, 0, 0, 20, 20);
    else     gfx_draw_text_over(screen, gx + 2, gy + 2, "Ag", up ? THEME_ACCENT_HI : THEME_TEXT_DIM);
    if (!up) for (int32_t i = 0; i < 2; i++) gfx_draw_line(screen, gx + 1 + i, gy + 18, gx + 17 + i, gy + 1, THEME_ERROR);

    /* Kapatma onayı beklenirken uyarı */
    if (g_armed != HIT_NONE) {
        gfx_fill_rect(screen, nx - 146, 2, 144, 32, THEME_BG_DEEP);
        gfx_draw_text_over(screen, nx - 142, 10, g_armed == HIT_SHUTDOWN ? "Kapat: tekrar tik" : "Y.Bas: tekrar tik", THEME_WARN);
    }

    rtc_time_t t;
    rtc_read_time(&t);
    int32_t cx = bar_clock_x(sw);
    gfx_fill_rect(screen, cx, 8, 1, 20, THEME_BORDER);
    s[0] = '\0';
    cmd_printf(s, sizeof(s), "%02u:%02u:%02u", t.hour, t.minute, t.second);
    gfx_draw_text_over(screen, cx + (BAR_CLOCK_W - 64) / 2, 2, s, THEME_WHITE);
    s[0] = '\0';
    cmd_printf(s, sizeof(s), "%02u.%02u.%u", t.day, t.month, t.year);
    gfx_draw_text_over(screen, cx + (BAR_CLOCK_W - 80) / 2, 18, s, THEME_TEXT_DIM);
    gfx_fill_rect(screen, cx + BAR_CLOCK_W, 8, 1, 20, THEME_BORDER);

    draw_power(screen, bar_rst_x(sw), g_icon_restart, "R", HIT_RESTART, hover);
    draw_power(screen, bar_off_x(sw), g_icon_shutdown, "K", HIT_SHUTDOWN, hover);
}

/* ── App launching ─────────────────────────────────────── */
static void desktop_ui_mark_icons_dirty(void) {
    compositor_damage(30 - 8, TASKBAR_HEIGHT + 24 - 8,
                      ICON_SIZE + 16, ICON_STRIDE * DESKTOP_ICON_COUNT + 16);
}

static void desktop_launch_app(int32_t app) {
    if (app < 0 || app >= DESKTOP_ICON_COUNT) return;

    /* Zaten açıksa yeni pencere açma: görünür yap ve öne getir */
    int32_t ids[WM_MAX_WINDOWS];
    for (uint32_t n = bar_windows(ids); n-- > 0; )
        if (title_app(wm_get_window(ids[n])->title) == app) { wm_focus_window(ids[n]); return; }

    const char *argv[] = { g_apps[app].elf, NULL };
    int pid = elf32_spawn_detached(g_apps[app].elf, argv);
    if (pid < 0) kerr("desktop", "cannot start %s (errno %d)", g_apps[app].elf, -pid);
}

/* ── Ağ simgesi ───────────────────────────────────────── */
#define NET_PANEL_TITLE "Ağ Durumu"                                /* user_apps/apps/agpanel */
#define NET_PANEL_APP   "/disk/fat0/bin/agpanel.elf"
#define SETTINGS_TITLE  "Ayarlar"
#define SETTINGS_APP    "/disk/fat0/bin/settings.elf"

static int32_t find_window(const char *title) {
    for (int32_t id = 0; id < WM_MAX_WINDOWS; id++) {
        window_t *w = wm_get_window(id);
        if (w && !w->close_requested && !kstrcmp(w->title, title)) return id;
    }
    return -1;
}

static bool launch(const char *elf, const char *arg) {
    const char *argv[] = { elf, arg, NULL };
    return elf32_spawn_detached(elf, argv) >= 0;
}

static void net_click(bool settings) {
    static uint32_t s_last_ms;
    uint32_t now = timer_get_uptime_ms();
    int32_t panel = find_window(NET_PANEL_TITLE);
    if (panel >= 0) {                                              /* ikinci tık paneli kapatır */
        struct zx_event ev = { 0 };
        ev.type = ZX_EV_CLOSE;
        wm_push_event(panel, &ev);
        if (!settings) return;
    }
    if (s_last_ms && now - s_last_ms < 700) return;                /* pencere açılana kadar ikinci kopya başlatma */
    s_last_ms = now;
    if (!settings) {
        if (!launch(NET_PANEL_APP, NULL)) kerr("desktop", "cannot start %s", NET_PANEL_APP);
        return;
    }
    int32_t open = find_window(SETTINGS_TITLE);
    if (open >= 0) { wm_focus_window(open); return; }
    /* Ayarlar uygulaması yazılana kadar panel bunu söyleyerek açılır */
    if (!launch(SETTINGS_APP, "ag")) launch(NET_PANEL_APP, "ayarlar");
}

bool desktop_ui_handle_right_click(int32_t x, int32_t y) {
    gfx_surface_t *screen = fb_get_screen_surface();
    if (y >= TASKBAR_HEIGHT) return false;
    if (bar_hit(screen ? (int32_t)screen->width : 1024, 0, x, y) == HIT_NET) net_click(true);
    return true;
}

/* ── Tıklama ───────────────────────────────────────────── */

/* Görünen pencere varsa hepsini küçült, yoksa hepsini geri getir */
static void toggle_show_desktop(const int32_t *ids, uint32_t n) {
    bool any = false;
    for (uint32_t i = 0; i < n; i++) if (wm_get_window(ids[i])->state != ZX_WIN_STATE_MINIMIZED) any = true;
    for (uint32_t i = 0; i < n; i++) wm_minimize_window(ids[i], any);
}

static void bar_click(int32_t sw, int32_t x, int32_t y) {
    int32_t ids[WM_MAX_WINDOWS];
    uint32_t n = bar_windows(ids);
    int32_t hit = bar_hit(sw, n, x, y);

    if (hit == HIT_SHUTDOWN || hit == HIT_RESTART) {
        /* Yanlışlıkla kapanmasın: ilk tık onay ister, ikincisi yapar */
        if (g_armed != hit) { g_armed = hit; g_armed_ms = timer_get_uptime_ms(); return; }
        g_armed = HIT_NONE;
        if (hit == HIT_SHUTDOWN) { system_poweroff(); return; }
        klog_flush_to_disk();
        outb(0x64, 0xFE);                        /* klavye denetleyicisi: işlemciyi sıfırla */
        return;
    }
    g_armed = HIT_NONE;
    if (hit == HIT_NET)  net_click(false);
    if (hit == HIT_LOGO) toggle_show_desktop(ids, n);
    if (hit < 0 || hit >= (int32_t)n) return;
    window_t *w = wm_get_window(ids[hit]);
    if (w->focused) wm_minimize_window(ids[hit], true);      /* öndeki pencere: küçült */
    else            wm_focus_window(ids[hit]);               /* arkadaki ya da küçültülmüş: öne getir */
}

bool desktop_ui_handle_click(int32_t x, int32_t y) {
    gfx_surface_t *screen = fb_get_screen_surface();
    int32_t w = screen ? (int32_t)screen->width : 1024;

    if (y < TASKBAR_HEIGHT) { bar_click(w, x, y); return true; }

    /* ── Check if click is on an active window ── */
    extern int32_t wm_window_at(int32_t x, int32_t y);
    if (wm_window_at(x, y) >= 0) return false;

    /* ── Desktop icon clicks (Windows/Linux davranışı) ──
     *   Tek tık  : simgeyi seçer
     *   Çift tık : uygulama zaten açıksa penceresini öne getirir,
     *              değilse yeni pencere açar
     *   Boş alana tık: seçimi kaldırır */
    int32_t ix = 30;
    int32_t iy = TASKBAR_HEIGHT + 24;
    int32_t hit = -1;
    if (x >= ix - 6 && x < ix + ICON_SIZE + 6) {
        for (int s = 0; s < DESKTOP_ICON_COUNT; s++) {
            int32_t top = iy + s * ICON_STRIDE;
            /* Etiket metni de tıklanabilir alana dahil */
            if (y >= top - 6 && y < top + ICON_SIZE + 22) { hit = s; break; }
        }
    }

    uint32_t now = timer_get_uptime_ms();
    bool is_double = (hit >= 0 && hit == g_last_click_icon &&
                      (now - g_last_click_ms) <= DOUBLE_CLICK_MS);

    if (hit != g_selected_icon) {
        desktop_ui_mark_icons_dirty();
        g_selected_icon = hit;
    }

    if (hit < 0) {
        g_last_click_icon = -1;
        return false;
    }

    if (is_double) {
        desktop_launch_app(hit);
        g_last_click_icon = -1;   /* Üçüncü tık yeni bir çift tık başlatmasın */
    } else {
        g_last_click_icon = hit;
        g_last_click_ms   = now;
    }
    return true;
}
