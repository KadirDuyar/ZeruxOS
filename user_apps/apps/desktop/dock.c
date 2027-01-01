/* =============================================================================
 * ZeruX OS — Masaüstü: alttaki uygulama çekmecesi (dock)
 * File: user_apps/apps/desktop/dock.c
 * =============================================================================
 * Tık: kapalıysa açar, arkadaysa öne getirir, öndeyse küçültür. Aynı programın birden çok
 * penceresi varsa sırayla gezer. Sağ tık: yeni pencere. Üstüne bırakılan dosya o programla açılır.
 *
 * Bir pencere yerine girince aşağı kayıp gizlenir; fare ekranın alt kenarına değince geri gelir,
 * üstünden ayrılınca yine gizlenir. Boş masaüstünde hep görünür.
 */
#include "shell.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "sys/stat.h"
#include "syscall.h"

#define PANEL_Y 6
#define PANEL_H 70
#define ART_Y   14
#define ART     48
#define ART_BIG 58
#define TIP_H   26
#define HIDE_MS 350                      /* fare ayrılınca bu kadar bekler */
#define SLIDE   28                       /* bir adımda kayma (25 ms) */
#define START_MS 3000                    /* açılan program bu sürede pencere açar; ikinci tık yeni kopya başlatmaz */

const struct dock_app DOCK_APP[DOCK_APPS] = {
    { TR_N("Files"),         "explorer.elf", "/disk/fat0/images/explorer.png", 1 },
    { "Aurora",           "aurora.elf",   "/disk/fat0/images/aurora.png", 1 },
    { TR_N("Text Editor"), "editor.elf",  "/disk/fat0/images/editor.png", 1 },
    { "Terminal",         "terminal.elf", "/disk/fat0/images/terminal.png", 0 },
    { TR_N("Pictures"),         "viewer.elf",    "/disk/fat0/images/viewer.png", 1 },
    { TR_N("Music"),            "music.elf",    "/disk/fat0/images/music.png", 1 },
    { TR_N("Video"),            "video.elf",    "/disk/fat0/images/video.png", 1 },
    { TR_N("Firewall"),  "firewall.elf", "/disk/fat0/images/firewall.png", 0 },
    { TR_N("Task Manager"), "taskmgr.elf",  "/disk/fat0/images/taskmgr.png", 0 },
    { TR_N("Settings"),          "settings.elf", "/disk/fat0/images/settings.png", 0 },
    { "Firefox",          "linuxekran.elf", "/linux/usr/share/pixmaps/firefox.png", 0 },      /* Linux bölümünde varsa: dock_count() */
};
#define FIREFOX "/usr/bin/firefox"

static zui_window_t   g_dock, g_tip;
static zui_surface_t *g_art[DOCK_APPS], *g_big[DOCK_APPS], *g_small[DOCK_APPS];
static int            g_start[DOCK_APPS], g_hover = -1, g_drop = -1;
static int32_t        g_x, g_y;          /* g_y: açıkken durduğu yer */
static int32_t        g_down;            /* kaç piksel aşağı kaymış: 0 açık, DOCK_H gizli */
static int            g_covered;

int dock_app_of(const char *program) {
    for (int i = 0; i < DOCK_APPS; i++) if (!strcasecmp(DOCK_APP[i].program, program)) return i;
    return -1;
}

int dock_count(void) {
    static int n;
    struct stat st;
    if (!n) n = stat(DOCK_APP[DOCK_APPS - 1].icon, &st) == 0 ? DOCK_APPS : DOCK_APPS - 1;
    return n;
}

int dock_cell(int32_t x) {
    if (x < DOCK_PAD || x >= DOCK_PAD + dock_count() * DOCK_CELL) return -1;
    return (x - DOCK_PAD) / DOCK_CELL;
}

zui_surface_t *dock_small(int app) { return g_small[app]; }

int dock_at(int32_t x, int32_t y) { return y >= g_y && !g_down && g_dock.id >= 0 ? dock_cell(x - g_x) : -1; }

static int windows_of(int app) {
    int n = 0;
    for (int i = 0; i < wins_count(); i++) n += wins_at(i)->app == app;
    return n;
}

static int starting(int app) { return g_start[app] && uptime_ms() - g_start[app] < START_MS && !windows_of(app); }

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_dock.surf;
    if (g_covered) zui_clear(s, t->bg_deep);                 /* arkada pencere varken duvar kağıdı parçası görünmesin */
    else           wall_copy(s, 0, 0, g_x, g_y, s->w, s->h);
    glass(s, 0, PANEL_Y, s->w, PANEL_H, 16, t->border, 200);
    glass(s, 1, PANEL_Y + 1, s->w - 2, PANEL_H - 2, 15, t->bg_deep, 190);
    for (int i = 0; i < dock_count(); i++) {
        int32_t x = DOCK_PAD + i * DOCK_CELL, cx = x + DOCK_CELL / 2;
        int big = i == g_hover || i == g_drop, front = 0, open = 0;
        zui_surface_t *img = big ? g_big[i] : g_art[i];
        int32_t size = big ? ART_BIG : ART;
        if (i == g_drop) glass(s, x + 2, PANEL_Y + 3, DOCK_CELL - 4, PANEL_H - 6, 10, t->accent, 90);
        if (img) zui_image_draw(s, cx - size / 2, ART_Y + ART - size, img);
        else {
            char two[3] = { DOCK_APP[i].program[0], DOCK_APP[i].program[1], 0 };
            zui_fill_round_rect(s, cx - ART / 2, ART_Y, ART, ART, 10, t->panel);
            zui_draw_round_rect(s, cx - ART / 2, ART_Y, ART, ART, 10, t->accent);
            zui_draw_text_over(s, cx - 8, ART_Y + 16, two, t->white);
        }
        for (int k = 0; k < wins_count(); k++) {
            if (wins_at(k)->app != i) continue;
            open = 1;
            front |= (int)wins_at(k)->focused;
        }
        if (front)            zui_fill_round_rect(s, cx - 8, 68, 16, 4, 2, t->accent_hi);
        else if (open)        zui_fill_circle(s, cx, 69, 2, t->text);
        else if (starting(i)) zui_fill_circle(s, cx, 69, 2, t->warn);
    }
    zui_win_present(&g_dock);
}

/* Farenin üstünde durduğu programın adı; dock'un biraz üstünde ayrı küçük bir pencere */
static void tip_show(int app) {
    const zui_theme_t *t = zui_theme_get();
    zui_win_close(&g_tip);
    if (app < 0) return;
    int32_t w = zui_text_width(tr(DOCK_APP[app].label)) + 20;
    int32_t x = g_x + DOCK_PAD + app * DOCK_CELL + (DOCK_CELL - w) / 2;
    if (zui_win_open(&g_tip, "", x, g_y - TIP_H - 4, w, TIP_H, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS | ZX_WIN_FLAG_HIDDEN,
                     ZX_WIN_LAYER_TASKBAR) < 0) return;
    zui_clear(&g_tip.surf, t->bg_deep);
    zui_draw_rect(&g_tip.surf, 0, 0, w, TIP_H, t->border);
    zui_draw_text_over(&g_tip.surf, 10, 5, tr(DOCK_APP[app].label), t->white);
    zui_win_present(&g_tip);
    zwin_set_visible(g_tip.id, 1);
}

/* ── Açma ───────────────────────────────────────────────────────────────── */

void dock_launch(int app, const char *arg) {
    char path[64];
    if (app == DOCK_APPS - 1) arg = FIREFOX;
    snprintf(path, sizeof(path), BIN_DIR "%s", DOCK_APP[app].program);
    const char *av[] = { path, arg, 0 };
    if (spawn(path, av) < 0) shell_error(tr(DOCK_APP[app].label));
    else g_start[app] = uptime_ms() | 1;
}

static void click(int app) {
    int first = -1, front = -1, next = -1;
    for (int i = 0; i < wins_count(); i++) {
        if (wins_at(i)->app != app) continue;
        if (first < 0) first = i;
        if (front >= 0 && next < 0) next = i;
        if (wins_at(i)->focused) front = i;
    }
    if (first < 0) { if (!starting(app)) dock_launch(app, 0); return; }
    if (front < 0) wins_click(first);
    else if (windows_of(app) == 1) wins_click(front);
    else zwin_focus(wins_at(next >= 0 ? next : first)->id);
}

void dock_target(int app) {
    if (app == g_drop) return;
    g_drop = app;
    draw();
}

int dock_open(int32_t sw, int32_t sh) {
    int32_t w = dock_count() * DOCK_CELL + 2 * DOCK_PAD;
    g_tip.id = -1;
    g_x = (sw - w) / 2;
    g_y = sh - DOCK_H;
    if (zui_win_open(&g_dock, "Dock", g_x, g_y, w, DOCK_H, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS | ZX_WIN_FLAG_HIDDEN,
                     ZX_WIN_LAYER_TASKBAR) < 0) return -1;
    for (int i = 0; i < dock_count(); i++) {
        zui_surface_t *img = zui_png_load(DOCK_APP[i].icon);
        g_art[i] = zui_image_shrink(img, ART);
        g_big[i] = zui_image_shrink(img, ART_BIG);
        g_small[i] = zui_image_shrink(img, 20);
        zui_image_destroy(img);
    }
    draw();
    return zwin_set_visible(g_dock.id, 1);
}

int dock_wanted(int covered, int shown, int near, int edge) { return !covered || edge || (shown && near); }

/* Gizleme ve kaydırma. m: fare; dönüş 1 = yeniden çiz */
static int slide(const struct zx_mouse_state *m) {
    static int away_ms, look_ms, open = 1;
    int now = uptime_ms(), dirty = 0;
    if (now - look_ms >= 100) {
        int over = wins_over(g_x, g_y, g_dock.surf.w, DOCK_H);
        look_ms = now;
        if (over != g_covered) { g_covered = over; dirty = 1; }
    }
    int across = m->x >= g_x && m->x < g_x + g_dock.surf.w, free = !m->buttons || shell_dragging();
    int edge = across && free && m->y >= g_y + DOCK_H - 2;   /* basılı tuşla pencere taşınırken açılmaz */
    int near = (across && m->y >= g_y) || shell_menu_open();
    if (dock_wanted(g_covered, open, near, edge)) { open = 1; away_ms = now; }
    else if (now - away_ms >= HIDE_MS) open = 0;

    int32_t want = open ? 0 : DOCK_H, was = g_down;
    if (want == was) return dirty;
    g_down = want > was ? (was + SLIDE < want ? was + SLIDE : want) : (was - SLIDE > want ? was - SLIDE : want);
    if (g_down == DOCK_H) zwin_set_visible(g_dock.id, 0);
    else {
        zwin_set_pos(g_dock.id, g_x, g_y + g_down);
        if (was == DOCK_H) { draw(); zwin_set_visible(g_dock.id, 1); }
    }
    return dirty;
}

void dock_tick(int dirty) {
    static int was_starting;
    struct zx_event ev;
    struct zx_mouse_state m;
    while (zui_win_poll(&g_dock, &ev, 0) == 1) {
        int app = ev.type == ZX_EV_MOUSE_DOWN ? dock_cell(ev.x) : -1;
        if (app < 0) continue;
        if (ev.a == ZX_BTN_LEFT)  { click(app); dirty = 1; }
        if (ev.a == ZX_BTN_RIGHT) { tip_show(-1); shell_dock_menu(app, g_x + ev.x, g_y); }
    }
    int mouse = zwin_get_mouse(&m) == 0, hover = g_hover;
    if (mouse) dirty |= slide(&m);
    if (g_down) hover = -1;
    else if (mouse && !m.buttons) hover = dock_at(m.x, m.y);
    if (hover != g_hover) { g_hover = hover; tip_show(hover); dirty = 1; }
    int now = 0;
    for (int i = 0; i < DOCK_APPS; i++) now |= starting(i) << i;
    if (now != was_starting) { was_starting = now; dirty = 1; }
    if (dirty && g_down < DOCK_H) draw();
}
