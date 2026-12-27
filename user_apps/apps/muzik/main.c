/* =============================================================================
 * ZeruX OS — Müzik
 * File: user_apps/apps/muzik/main.c
 * =============================================================================
 * muzik [dosya]   MP3/WAV çalar, klasördeki öteki parçaları listeler. Dosya verilmezse
 *                 kullanıcının muzik klasörünü, yoksa masaüstünü ve diskin kökünü açar
 * muzik test      penceresiz denetim (systest çağırır)
 *
 * Klavye: boşluk duraklatır, sol/sağ parçada ileri-geri sarar, yukarı/aşağı ses düzeyi,
 * PgUp/PgDn önceki-sonraki parça, Esc kapatır. Fare: listedeki parçaya tık çalar.
 */
#include "apptest.h"
#include "dirent.h"
#include "errno.h"
#include "files.h"
#include "string.h"
#include "syscall.h"
#include "zsplay.h"
#include "zui.h"

#define APP_NAME   "Müzik"               /* masaüstü simgeyi pencere başlığının sonundan tanır */
#define MAX_TRACKS 256
#define PAD        14
#define HEAD_H     128
#define ROW_H      24
#define VOL_W      110
#define SEEK_Y     58
#define BTN_Y      84
#define FEED_MS    20

enum { B_PREV, B_PLAY, B_NEXT, B_COUNT };
enum { DRAG_NONE, DRAG_SEEK, DRAG_VOL };

static zui_window_t g_win;
static zui_button_t g_btn[B_COUNT];
static zs_player_t  g_p;
static char g_dir[ZX_PATH_MAX];
static char g_track[MAX_TRACKS][ZX_NAME_MAX];
static int  g_tracks, g_cur = -1, g_scroll, g_drag;
static uint32_t g_drag_at;                        /* sürüklenen sarma çubuğu, binde */
static char g_error[96];

/* ── Parça listesi ──────────────────────────────────────────────────────── */

/* Ada göre sıralı */
static int tracks_load(const char *dir) {
    int fd = open(dir, O_RDONLY);
    g_tracks = 0;
    g_cur = -1;
    g_scroll = 0;
    if (fd < 0) return -1;
    struct dirent *e;
    for (int i = 0; g_tracks < MAX_TRACKS && (e = readdir(fd, i)); i++) {
        if (!files_is_audio(e->name)) continue;
        int p = g_tracks++;
        for (; p > 0 && strcasecmp(g_track[p - 1], e->name) > 0; p--) strcpy(g_track[p], g_track[p - 1]);
        strncpy(g_track[p], e->name, ZX_NAME_MAX - 1);
        g_track[p][ZX_NAME_MAX - 1] = '\0';
    }
    close(fd);
    return g_tracks;
}

static int rows(void) { int n = (g_win.surf.h - HEAD_H) / ROW_H; return n < 1 ? 1 : n; }

static void scroll_to(int y) {
    int max = g_tracks - rows();
    g_scroll = y > max ? max : y;
    if (g_scroll < 0) g_scroll = 0;
}

static void device_error(void) {
    snprintf(g_error, sizeof(g_error), "%s", errno == ENOENT ? "Ses aygıtı yok" :
             errno == EBUSY ? "Ses aygıtını başka bir program kullanıyor" : strerror(errno));
}

static int play_track(int i) {
    char path[ZX_PATH_MAX], title[ZX_NAME_MAX + 16];
    if (i < 0 || i >= g_tracks) return -1;
    g_cur = i;
    g_error[0] = '\0';
    if (i < g_scroll) scroll_to(i);
    if (i >= g_scroll + rows()) scroll_to(i - rows() + 1);
    int r = path_join(g_dir, g_track[i], path) < 0 ? ZS_ERR_ARG : zs_player_open(&g_p, path);
    if (r < 0) {
        snprintf(g_error, sizeof(g_error), "%s", zs_error(r));
        zs_player_close(&g_p);
    }
    if (g_win.surf.pixels) {
        snprintf(title, sizeof(title), "%s - %s", g_track[i], APP_NAME);
        zwin_set_title(g_win.id, title);
    }
    return r;
}

static int open_file(const char *path) {
    const char *name = path_name(path);
    path_parent(path, g_dir);
    if (tracks_load(g_dir) < 0) return -1;
    for (int i = 0; i < g_tracks; i++) if (!strcasecmp(g_track[i], name)) return play_track(i);
    errno = ENOENT;
    return -1;
}

static void open_default(void) {
    static const char *const SUB[] = { "muzik", "desktop" };
    for (int i = 0; i < 2; i++) {
        path_home(SUB[i], g_dir);
        if (tracks_load(g_dir) > 0) return;
    }
    strcpy(g_dir, "/disk/fat0");
    if (tracks_load(g_dir) <= 0) path_home("muzik", g_dir);       /* boş listede dosyanın konacağı yer yazılır */
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void clock_text(char *out, int cap, uint32_t ms) {
    snprintf(out, cap, "%u:%02u", ms / 60000, ms / 1000 % 60);
}

static uint32_t position(void) {                  /* binde */
    uint32_t total = g_p.total_ms / 1000, ms = zs_player_ms(&g_p);
    if (g_drag == DRAG_SEEK) return g_drag_at;
    if (!total || g_p.fd < 0) return 0;
    return ms / total > 1000 ? 1000 : ms / total;
}

static int32_t vol_x(void) { return g_win.surf.w - PAD - VOL_W; }

static void slider(zui_surface_t *s, const zui_theme_t *t, int32_t x, int32_t y, int32_t w, uint32_t value, uint32_t max) {
    int32_t at = (int32_t)((uint32_t)w * value / max);
    zui_fill_round_rect(s, x, y, w, 6, 3, t->raised);
    if (at > 5) zui_fill_round_rect(s, x, y, at, 6, 3, t->accent);
    zui_fill_circle(s, x + at, y + 3, 6, t->accent_hi);
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    char line[160], now[16], total[16];
    zui_fill_rect(s, 0, 0, s->w, HEAD_H, t->panel);
    zui_draw_text_clipped(s, PAD, 10, s->w - 2 * PAD, g_cur >= 0 ? g_track[g_cur] : "Parça seçilmedi", t->white, 0, t->panel);
    if (g_error[0]) {
        zui_draw_text_clipped(s, PAD, 31, s->w - 2 * PAD, g_error, t->error, 0, t->panel);
    } else if (g_p.fd >= 0) {
        clock_text(now, sizeof(now), g_drag == DRAG_SEEK ? g_p.total_ms / 1000 * g_drag_at : zs_player_ms(&g_p));
        clock_text(total, sizeof(total), g_p.total_ms);
        snprintf(line, sizeof(line), "%s / %s%s   %s  %u Hz", now, g_p.type == ZS_MP3 ? "~" : "", total,
                 g_p.type == ZS_MP3 ? "MP3" : "WAV", g_p.rate);
        zui_draw_text_clipped(s, PAD, 31, s->w - 2 * PAD, line, t->text_dim, 0, t->panel);
    }
    slider(s, t, PAD, SEEK_Y, s->w - 2 * PAD, position(), 1000);
    g_btn[B_PLAY].label = g_p.paused || !zs_player_active(&g_p) ? "Çal" : "Duraklat";
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    zui_draw_text_over(s, vol_x() - 36, BTN_Y + 6, "Ses", t->text_dim);
    slider(s, t, vol_x(), BTN_Y + 11, VOL_W, g_p.volume, 100);
    zui_fill_rect(s, 0, HEAD_H - 1, s->w, 1, t->border);

    zui_fill_rect(s, 0, HEAD_H, s->w, s->h - HEAD_H, t->bg_deep);
    if (!g_tracks) {
        zui_draw_text_over(s, PAD, HEAD_H + 14, "Bu klasörde müzik yok (mp3, wav):", t->text_dim);
        zui_draw_text_clipped(s, PAD, HEAD_H + 36, s->w - 2 * PAD, g_dir, t->text_dim, 0, t->bg_deep);
    }
    scroll_to(g_scroll);
    for (int i = 0; i <= rows() && g_scroll + i < g_tracks; i++) {
        int32_t y = HEAD_H + i * ROW_H;
        int k = g_scroll + i;
        if (k == g_cur) zui_fill_rect(s, 0, y, s->w, ROW_H, t->raised);
        zui_draw_text_clipped(s, PAD, y + 4, s->w - 2 * PAD - 10, g_track[k], k == g_cur ? t->accent_hi : t->text, 0, t->bg_deep);
    }
    if (g_tracks > rows()) zui_draw_scrollbar(s, s->w - 10, HEAD_H, s->h - HEAD_H, g_tracks, rows(), g_scroll);
    zui_win_present(&g_win);
}

/* ── Olaylar ────────────────────────────────────────────────────────────── */

static void toggle(void) {
    if (g_p.fd >= 0 && zs_player_active(&g_p)) { g_error[0] = '\0'; zs_player_pause(&g_p, !g_p.paused); }
    else play_track(g_cur < 0 ? 0 : g_cur);
}

static void step(int dir) {
    if (g_tracks) play_track((g_cur + dir + g_tracks) % g_tracks);
}

static void seek(uint32_t permille) {
    if (g_p.fd < 0) return;
    int r = zs_player_seek(&g_p, permille);
    if (r < 0) snprintf(g_error, sizeof(g_error), "%s", zs_error(r));
}

static void seek_by(int seconds) {
    int total = (int)(g_p.total_ms / 1000), at = (int)(zs_player_ms(&g_p) / 1000) + seconds;
    if (total) seek(at <= 0 ? 0 : (uint32_t)(at * 1000 / total));
}

static uint32_t along(int32_t x, int32_t x0, int32_t w, uint32_t max) {
    return x <= x0 ? 0 : x >= x0 + w ? max : (uint32_t)(x - x0) * max / (uint32_t)w;
}

static int on_key(const struct zx_event *ev) {
    switch (ev->a) {
        case ZX_KEY_PGUP:  step(-1); return 1;
        case ZX_KEY_PGDN:  step(1); return 1;
        case ZX_KEY_LEFT:  seek_by(-5); return 1;
        case ZX_KEY_RIGHT: seek_by(5); return 1;
        case ZX_KEY_UP:    zs_player_volume(&g_p, g_p.volume + 5); return 1;
        case ZX_KEY_DOWN:  zs_player_volume(&g_p, g_p.volume < 5 ? 0 : g_p.volume - 5); return 1;
        default: break;
    }
    if (ev->b == ' ') { toggle(); return 1; }
    return 0;
}

static int on_event(const struct zx_event *ev) {
    int32_t w = g_win.surf.w;
    int dirty = 0;
    if (ev->type == ZX_EV_RESIZE)      { zui_win_remap(&g_win); return 1; }
    if (ev->type == ZX_EV_KEY_DOWN)    return on_key(ev);
    if (ev->type == ZX_EV_MOUSE_WHEEL) { scroll_to(g_scroll + (ev->a > 0 ? -3 : 3)); return 1; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT) {
        if (ev->y >= HEAD_H) { play_track(g_scroll + (ev->y - HEAD_H) / ROW_H); return 1; }
        if (ev->y >= SEEK_Y - 7 && ev->y < SEEK_Y + 14 && g_p.fd >= 0 && g_p.total_ms) g_drag = DRAG_SEEK;
        else if (ev->y >= BTN_Y && ev->x >= vol_x() - 7) g_drag = DRAG_VOL;
    }
    if (g_drag == DRAG_SEEK) g_drag_at = along(ev->x, PAD, w - 2 * PAD, 1000);
    if (g_drag == DRAG_VOL)  zs_player_volume(&g_p, along(ev->x, vol_x(), VOL_W, 100));
    if (g_drag) {
        if (ev->type == ZX_EV_MOUSE_UP) { if (g_drag == DRAG_SEEK) seek(g_drag_at); g_drag = DRAG_NONE; }
        return 1;
    }
    for (int i = 0; i < B_COUNT; i++) {
        int r = zui_button_event(&g_btn[i], ev);
        g_btn[i].state &= ~ZUI_STATE_FOCUSED;     /* boşluk tuşu her zaman duraklatır */
        if (r == 1) { if (i == B_PLAY) toggle(); else step(i == B_PREV ? -1 : 1); }
        dirty |= r;
    }
    return dirty != 0;
}

/* Aygıtı besler, parça bitince sıradakine geçer. 1 = ekran değişti */
static int tick(void) {
    static uint32_t shown;
    if (g_p.fd < 0 || g_p.paused) return 0;
    if (zs_player_pump(&g_p) < 0) { device_error(); zs_player_pause(&g_p, 1); return 1; }
    if (!zs_player_active(&g_p)) {
        zs_player_close(&g_p);
        if (g_cur + 1 < g_tracks) play_track(g_cur + 1);
        return 1;
    }
    uint32_t now = zs_player_ms(&g_p) / 250;
    if (now == shown) return 0;
    shown = now;
    return 1;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

static int self_test(void) {
    static const char junk[] = "ID3 bozuk";
    char dir[ZX_PATH_MAX], a[ZX_PATH_MAX], b[ZX_PATH_MAX], text[16];
    int ok = sec_data_dir(dir, sizeof(dir) - 16) == 0 && path_join(dir, "b.MP3", a) == 0 && path_join(dir, "a.wav", b) == 0;
    int f1 = creat(a), f2 = creat(b);
    ok &= f1 >= 0 && write(f1, junk, sizeof(junk)) > 0 && f2 >= 0;
    if (f1 >= 0) close(f1);
    if (f2 >= 0) close(f2);
    app_check(ok && zs_player_init(&g_p) == 0 && tracks_load(dir) == 2 && !strcmp(g_track[0], "a.wav") && !strcmp(g_track[1], "b.MP3"),
              "muzik: yalnizca ses dosyalari, ada gore sirali");
    app_check(open_file(a) < 0 && g_cur == 1 && g_error[0] && g_p.fd < 0, "muzik: bozuk dosya reddedilir, program ayakta");
    step(1);
    app_check(g_cur == 0 && g_error[0], "muzik: son parcadan basa donuyor");
    unlink(a);
    unlink(b);
    app_check(tracks_load(dir) == 0 && play_track(0) < 0 && open_file("/disk/fat0/yok.mp3") < 0, "muzik: bos liste ve olmayan dosya");
    clock_text(text, sizeof(text), 125999);
    app_check(!strcmp(text, "2:05") && along(5, 10, 100, 1000) == 0 && along(60, 10, 100, 1000) == 500 && along(500, 10, 100, 1000) == 1000,
              "muzik: sure yazisi ve cubuk hesabi");
    zs_player_free(&g_p);
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    static const struct { const char *label; int32_t w; } B[B_COUNT] = { { "<<", 40 }, { "Çal", 90 }, { ">>", 40 } };
    int32_t x = PAD;
    for (int i = 0; i < B_COUNT; i++) {
        zui_button_init(&g_btn[i], i, x, BTN_Y, B[i].w, 28, B[i].label, i == B_PLAY);
        x += B[i].w + 6;
    }
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    if (zs_player_init(&g_p) < 0) { printf("muzik: bellek yetersiz\n"); return 1; }
    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_win_open(&g_win, APP_NAME, ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 440, 340, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("muzik: pencere acilamadi: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 380, 200);
    if (argc > 1) {
        if (open_file(argv[1]) < 0 && !g_error[0]) snprintf(g_error, sizeof(g_error), "%s", strerror(errno));
    } else open_default();
    draw();

    for (;;) {
        struct zx_event ev;
        int busy = g_p.fd >= 0 && !g_p.paused;
        int r = zui_win_poll(&g_win, &ev, busy ? FEED_MS : -1), dirty = 0;
        if (r < 0) break;
        for (; r == 1; r = zui_win_poll(&g_win, &ev, 0)) {       /* biriken olaylar tek çizimde */
            if (ev.type == ZX_EV_CLOSE || (ev.type == ZX_EV_KEY_DOWN && ev.a == ZX_KEY_ESC)) goto done;
            dirty |= on_event(&ev);
        }
        dirty |= tick();
        if (dirty) draw();
    }
done:
    zs_player_free(&g_p);
    zui_win_close(&g_win);
    return 0;
}
