/* =============================================================================
 * ZeruX OS — Video
 * File: user_apps/apps/video/main.c
 * =============================================================================
 * video [dosya]       AVI (MJPEG + PCM/MP3) oynatır. Dosya verilmezse kullanıcının videos,
 *                     downloads ve desktop klasörlerindeki videoları listeler
 * video speed DOSYA   penceresiz: bu bilgisayar saniyede kaç kare açabiliyor
 * video test          penceresiz denetim (systest çağırır)
 *
 * Klavye: boşluk duraklatır, sol/sağ 5 sn sarar, yukarı/aşağı ses, F ya da çift tık tam ekran,
 * Esc tam ekrandan, sonra listeye, sonra programdan çıkar.
 *
 * Saat sestir: ses aygıtının çaldığı an hangi kareye denk geliyorsa o gösterilir. Bilgisayar
 * yetişemezse kare atlanır, ses kesilmez; yine yetişemezse görüntü yarı boyda açılır.
 */
#include "apptest.h"
#include "avi.h"
#include "dirent.h"
#include "errno.h"
#include "files.h"
#include "lang.h"
#include "onden.h"
#include "ses.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "videotest.h"
#include "zjpeg.h"
#include "zui.h"

#define APP_NAME  tr("Video")
#define BAR_H     44
#define PAD       10
#define VOL_W     80
#define TIME_W    112
#define ROW_H     26
#define LIST_MAX  128
#define SHOW_MS   2500                           /* tam ekranda fare durunca düğmeler gizlenir */
#define DBL_MS    400

enum { B_LIST, B_PLAY, B_FULL, B_COUNT };
enum { DRAG_NONE, DRAG_SEEK, DRAG_VOL };

static zui_window_t  g_win, g_big, *g_out = &g_win;          /* g_big: tam ekran penceresi */
static zui_button_t  g_btn[B_COUNT];
static avi_t         g_avi = { .fd = -1 };
static int           g_open, g_paused, g_ended, g_listed, g_drag, g_half;
static uint32_t      g_t0, g_pos, g_shown, g_drag_ms, g_volume = 80;     /* g_t0: videonun başladığı an; g_pos: duraklatılan yer */
static uint8_t      *g_buf;
static uint32_t      g_cap;
static zui_surface_t g_img;                      /* açılmış son kare */
static uint32_t      g_slow, g_skipped;
static int           g_mouse_ms;
static char          g_name[ZX_NAME_MAX], g_error[96];
static char          g_list[LIST_MAX][ZX_PATH_MAX];
static int           g_count, g_scroll;

#define NONE 0xFFFFFFFFu

/* ── Kare ───────────────────────────────────────────────────────────────── */

static void *pix_alloc(uint32_t n) { return malloc(n); }
static void  pix_free(void *p)     { free(p); }

static void image_drop(void) {
    free(g_img.pixels);
    memset(&g_img, 0, sizeof(g_img));
}

/* 0 | -1: kare bozuk ya da boş, eskisi ekranda kalır */
static int show(uint32_t i) {
    zjpeg_opts_t opts = { pix_alloc, pix_free, g_half ? (g_avi.w + 1) / 2 : 0, g_half ? (g_avi.h + 1) / 2 : 0 };
    zjpeg_image_t img;
    int n = avi_frame(&g_avi, i, g_buf, g_cap);
    g_shown = i;
    if (n < 0 || zjpeg_decode(g_buf, (uint32_t)n, &opts, &img) != ZJPEG_OK) return -1;
    image_drop();
    zui_surface_wrap(&g_img, img.pixels, (int32_t)img.width, (int32_t)img.height, (int32_t)img.width);
    return 0;
}

/* ── Oynatma ────────────────────────────────────────────────────────────── */

static uint32_t duration(void) { return avi_ms(&g_avi, g_avi.video.n); }
static uint32_t position(void) {
    uint32_t end = duration(), at = g_paused ? g_pos : (uint32_t)uptime_ms() - g_t0;
    return at > end ? end : at;
}

static void seek(uint32_t ms) {
    uint32_t last = avi_ms(&g_avi, g_avi.video.n - 1);
    if (ms > last) ms = last;
    g_pos = ms;
    g_t0 = (uint32_t)uptime_ms() - ms;
    g_shown = NONE;
    g_ended = 0;
    if (g_paused) ses_stop(); else ses_start(&g_avi, ms);
}

static void pause(int on) {
    if (on == g_paused) return;
    uint32_t at = position();
    g_paused = on;
    seek(on || !g_ended ? at : 0);
}

static void video_close(void) {
    ses_stop();
    onden_stop();
    avi_close(&g_avi);
    image_drop();
    free(g_buf);
    g_buf = 0;
    g_open = 0;
}

static int video_open(const char *path) {
    video_close();
    strncpy(g_name, path_name(path), sizeof(g_name) - 1);
    int r = avi_open(&g_avi, path), e = errno;
    g_cap = 0;
    for (uint32_t i = 0; r == 0 && i < g_avi.video.n; i++) if (g_avi.video.c[i].len > g_cap) g_cap = g_avi.video.c[i].len;
    g_cap = AVI_ROOM(g_cap);
    if (r == 0 && !(g_buf = malloc(g_cap))) r = AVI_ERR_MEM;
    if (r < 0) {
        if (r == AVI_ERR_CODEC) snprintf(g_error, sizeof(g_error), tr("Video format %s is not supported yet."), g_avi.codec);
        else snprintf(g_error, sizeof(g_error), "%s", r == AVI_ERR_IO ? strerror(e) : r == AVI_ERR_MEM ? tr("Out of memory") :
                      r == AVI_ERR_BIG ? tr("Files larger than 2 GB cannot be played.") : tr("Not an AVI file, or it is damaged."));
        video_close();
        return r;
    }
    onden_start(g_avi.fd, g_avi.size);
    g_error[0] = '\0';
    g_open = 1;
    g_paused = g_half = 0;
    g_slow = g_skipped = 0;
    ses_volume(g_volume);
    seek(0);
    return 0;
}

/* Saati sese uydurur, zamanı gelen kareyi açar. 1 = yeni kare, 2 = video bitti */
static int advance(void) {
    uint32_t heard;
    if (!g_open) return 0;
    if (g_paused) return g_shown == NONE && show(avi_at(&g_avi, g_pos)) == 0;
    if (ses_clock(&heard)) {
        int32_t late = (int32_t)((uint32_t)uptime_ms() - g_t0 - heard);
        if (late > 30 || late < -30) g_t0 += (uint32_t)late;
    }
    uint32_t now = (uint32_t)uptime_ms() - g_t0, i = avi_at(&g_avi, now);
    if ((int32_t)now < 0) i = 0;                             /* saat sese göre geri alınmış olabilir */
    if (i >= g_avi.video.n) {
        pause(1);
        g_ended = 1;
        g_pos = duration();
        g_shown = g_avi.video.n - 1;
        return 2;
    }
    if (i == g_shown) return 0;
    if (g_shown != NONE && i > g_shown + 1) {                /* yetişemiyor: iki saniyede on kareden çok atladıysa yarı boya geç */
        g_skipped += i - g_shown - 1;
        g_slow += i - g_shown - 1;
        if (g_slow > 10 && !g_half && g_avi.w >= 320) g_half = 1;
    } else if (g_slow && i % 5 == 0) g_slow--;
    return show(i) == 0;
}

/* Sıradaki kareye kalan süre (ms) */
static int next_wait(void) {
    if (!g_open || g_paused) return 200;
    int left = (int)(avi_ms(&g_avi, g_shown + 1) - ((uint32_t)uptime_ms() - g_t0));
    return g_shown == NONE || left < 1 ? 1 : left > 40 ? 40 : left;
}

/* ── Liste ──────────────────────────────────────────────────────────────── */

static void list_add(const char *dir) {
    int fd = open(dir, O_RDONLY);
    struct dirent *e;
    if (fd < 0) return;
    for (int i = 0; g_count < LIST_MAX && (e = readdir(fd, i)); i++)
        if (files_is_video(e->name) && path_join(dir, e->name, g_list[g_count]) == 0) g_count++;
    close(fd);
}

static void list_load(void) {
    static const char *const SUB[] = { "videos", "downloads", "desktop" };
    char dir[ZX_PATH_MAX];
    g_count = g_scroll = 0;
    for (int i = 0; i < 3; i++) { path_home(SUB[i], dir); list_add(dir); }
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static int     bar_shown(void) { return g_out == &g_win || g_paused || g_drag || uptime_ms() - g_mouse_ms < SHOW_MS; }
static int32_t seek_x(void)    { return g_btn[B_PLAY].x + g_btn[B_PLAY].w + 12 + TIME_W; }
static int32_t vol_x(void)     { return g_btn[B_FULL].x - 14 - VOL_W; }
static int32_t seek_w(void)    { return vol_x() - 36 - seek_x(); }

static void layout(void) {
    int32_t w = g_out->surf.w, y = g_out->surf.h - BAR_H + 8;
    zui_button_init(&g_btn[B_LIST], B_LIST, PAD, y, 76, 28, tr("Videos"), 0);
    zui_button_init(&g_btn[B_PLAY], B_PLAY, PAD + 82, y, 84, 28, "", 1);
    zui_button_init(&g_btn[B_FULL], B_FULL, w - PAD - 100, y, 100, 28, "", 0);
}

/* Görüntünün pencerede oranı bozulmadan kapladığı yer */
static struct zx_rect place(int32_t w, int32_t h) {
    struct zx_rect r = { 0, 0, w, h };
    int32_t vw = (int32_t)g_avi.w, vh = (int32_t)g_avi.h;
    if (w * vh > h * vw) { r.w = h * vw / vh; r.x = (w - r.w) / 2; }
    else                 { r.h = w * vh / vw; r.y = (h - r.h) / 2; }
    return r;
}

static void draw_bar(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_out->surf;
    int32_t y = s->h - BAR_H;
    char line[48];
    uint32_t at = g_drag == DRAG_SEEK ? g_drag_ms : position(), end = duration();
    zui_fill_rect(s, 0, y, s->w, BAR_H, t->panel);
    zui_fill_rect(s, 0, y, s->w, 1, t->border);
    g_btn[B_PLAY].label = g_paused ? tr("Play") : tr("Pause");
    g_btn[B_FULL].label = g_out == &g_big ? tr("Window") : tr("Full screen");
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    snprintf(line, sizeof(line), "%u:%02u / %u:%02u", at / 60000, at / 1000 % 60, end / 60000, end / 1000 % 60);
    zui_draw_text_over(s, seek_x() - TIME_W, y + 14, line, t->text);
    if (seek_w() > 20) zui_draw_slider(s, seek_x(), y + 19, seek_w(), avi_muldiv(at, 1000, end ? end : 1), 1000, 1);
    zui_draw_speaker(s, vol_x() - 28, y + 12, g_volume ? 2 : -1, t->text_dim);
    zui_draw_slider(s, vol_x(), y + 19, VOL_W, g_volume, 100, 1);
}

static void draw_picture(void) {
    zui_surface_t *s = &g_out->surf;
    int32_t h = s->h - (g_out == &g_win ? BAR_H : 0);
    struct zx_rect r = place(s->w, h);
    zui_fill_rect(s, 0, 0, s->w, r.y, 0);
    zui_fill_rect(s, 0, r.y + r.h, s->w, h - r.y - r.h, 0);
    zui_fill_rect(s, 0, r.y, r.x, r.h, 0);
    zui_fill_rect(s, r.x + r.w, r.y, s->w - r.x - r.w, r.h, 0);
    if (g_img.pixels) zui_stretch_blit(s, r.x, r.y, r.w, r.h, &g_img, 0, 0, g_img.w, g_img.h);
    else              zui_fill_rect(s, r.x, r.y, r.w, r.h, 0);
    const char *note = ses_note();
    if (note[0] && g_out == &g_win) zui_draw_text_clipped(s, PAD, 8, s->w - 2 * PAD, note, zui_theme_get()->warn, 0, 0);
}

static void draw_list(void) {
    static const char HOW[] = "ffmpeg -i film.mp4 -c:v mjpeg -q:v 4 -c:a libmp3lame film.avi";
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    int32_t y = 12, foot = s->h - 62;
    zui_clear(s, t->bg_deep);
    if (g_error[0]) {
        zui_draw_text_clipped(s, PAD, y, s->w - 2 * PAD, g_name, t->white, 0, 0);
        zui_draw_text_clipped(s, PAD, y + 20, s->w - 2 * PAD, g_error, t->error, 0, 0);
        y += 50;
    }
    zui_draw_text_over(s, PAD, y, g_count ? tr("Videos") : tr("No videos in your videos, downloads or desktop folder."), t->accent_hi);
    y += 26;
    int rows = (foot - y) / ROW_H;
    if (g_scroll > g_count - rows) g_scroll = g_count - rows;
    if (g_scroll < 0) g_scroll = 0;
    for (int i = 0; i < rows && g_scroll + i < g_count; i++) {
        if (i & 1) zui_fill_rect(s, 0, y + i * ROW_H, s->w, ROW_H, t->bg);
        zui_draw_text_clipped(s, PAD + 6, y + i * ROW_H + 5, s->w - 2 * PAD - 16, path_name(g_list[g_scroll + i]), t->text, 0, 0);
    }
    if (g_count > rows) zui_draw_scrollbar(s, s->w - 10, y, rows * ROW_H, g_count, rows, g_scroll);
    zui_fill_rect(s, 0, foot, s->w, s->h - foot, t->panel);
    zui_draw_text_clipped(s, PAD, foot + 10, s->w - 2 * PAD, tr("ZeruX plays AVI files with MJPEG video. To convert others on a computer:"), t->text_dim, 0, 0);
    zui_draw_text_clipped(s, PAD, foot + 32, s->w - 2 * PAD, HOW, t->text, 0, 0);
}

static int list_hit(int32_t y) {
    int32_t top = (g_error[0] ? 62 : 12) + 26, foot = g_win.surf.h - 62;
    if (y < top || y >= top + (foot - top) / ROW_H * ROW_H) return -1;
    int i = g_scroll + (y - top) / ROW_H;
    return i < g_count ? i : -1;
}

static void draw(void) {
    if (!g_open) draw_list();
    else { draw_picture(); if (bar_shown()) draw_bar(); }
    zui_win_present(g_out);
}

/* ── Pencere ────────────────────────────────────────────────────────────── */

static void full_screen(int on) {
    if (on == (g_out == &g_big)) return;
    if (!on) {
        zui_win_close(&g_big);
        g_out = &g_win;
        zwin_focus(g_win.id);
    } else {
        /* Boyutu kernel ekrana göre verir */
        if (zui_win_open(&g_big, g_name, 0, 0, 640, 480, ZX_WIN_FLAG_FULLSCREEN, ZX_WIN_LAYER_NORMAL) < 0) return;
        g_out = &g_big;
        g_mouse_ms = uptime_ms();
    }
    layout();
}

static void set_title(void) {
    char title[ZX_NAME_MAX + 16];
    snprintf(title, sizeof(title), g_open ? "%s - %s" : "%s%s", g_open ? g_name : APP_NAME, g_open ? APP_NAME : "");
    zwin_set_title(g_win.id, title);
}

static void start(const char *path) {
    char file[ZX_PATH_MAX];
    strncpy(file, path, sizeof(file) - 1);
    file[sizeof(file) - 1] = '\0';
    if (video_open(file) < 0) list_load();
    set_title();
}

static void to_list(void) {
    full_screen(0);
    video_close();
    g_error[0] = '\0';
    list_load();
    g_listed = 1;
    set_title();
}

static void set_volume(int v) {
    g_volume = v < 0 ? 0 : v > 100 ? 100 : (uint32_t)v;
    ses_volume(g_volume);
}

static void seek_by(int ms) {
    int at = (int)position() + ms;
    seek(at < 0 ? 0 : (uint32_t)at);
}

/* 1 = yeniden çiz, -1 = program kapanmalı */
static int on_key(const struct zx_event *ev) {
    if (ev->a == ZX_KEY_ESC) {
        if (g_out == &g_big) full_screen(0);
        else if (g_open && g_listed) to_list();
        else return -1;
        return 1;
    }
    if (!g_open) return 0;
    switch (ev->a) {
        case ZX_KEY_LEFT:  seek_by(-5000); return 1;
        case ZX_KEY_RIGHT: seek_by(5000); return 1;
        case ZX_KEY_HOME:  seek(0); return 1;
        case ZX_KEY_UP:    set_volume((int)g_volume + 5); return 1;
        case ZX_KEY_DOWN:  set_volume((int)g_volume - 5); return 1;
        case ZX_KEY_F11: case 'f': case 'F': full_screen(g_out == &g_win); return 1;
        default: break;
    }
    if (ev->b != ' ') return 0;
    pause(!g_paused);
    return 1;
}

static int on_mouse(const struct zx_event *ev) {
    static int click_ms = -DBL_MS;
    int32_t y = g_out->surf.h - BAR_H;
    int dirty = 0, press = ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT;
    g_mouse_ms = uptime_ms();
    if (!g_open) {
        int i = press ? list_hit(ev->y) : -1;
        if (ev->type == ZX_EV_MOUSE_WHEEL) g_scroll += ev->a > 0 ? -3 : 3;
        if (i >= 0) { g_listed = 1; start(g_list[i]); }
        return i >= 0 || ev->type == ZX_EV_MOUSE_WHEEL;
    }
    if (ev->type == ZX_EV_MOUSE_WHEEL) { set_volume((int)g_volume + (ev->a > 0 ? 5 : -5)); return 1; }
    if (press && ev->y < y) {                                /* görüntüye tık: duraklat, çift tık: tam ekran */
        int now = uptime_ms(), twice = now - click_ms <= DBL_MS;
        click_ms = twice ? now - DBL_MS - 1 : now;
        pause(!g_paused);
        if (twice) full_screen(g_out == &g_win);
        return 1;
    }
    if (press && ev->x >= seek_x() - 7 && ev->x < seek_x() + seek_w() + 7) g_drag = DRAG_SEEK;
    if (press && ev->x >= vol_x() - 7 && ev->x < vol_x() + VOL_W + 7)      g_drag = DRAG_VOL;
    if (g_drag == DRAG_SEEK) g_drag_ms = avi_muldiv(duration(), zui_slider_at(ev->x, seek_x(), seek_w(), 1000), 1000);
    if (g_drag == DRAG_VOL)  set_volume((int)zui_slider_at(ev->x, vol_x(), VOL_W, 100));
    if (g_drag) {
        if (ev->type == ZX_EV_MOUSE_UP) { if (g_drag == DRAG_SEEK) seek(g_drag_ms); g_drag = DRAG_NONE; }
        return 1;
    }
    for (int i = 0; i < B_COUNT; i++) {
        int r = zui_button_event(&g_btn[i], ev);
        g_btn[i].state &= ~ZUI_STATE_FOCUSED;
        dirty |= r != 0;
        if (r != 1) continue;
        if (i == B_LIST) to_list();
        if (i == B_PLAY) pause(!g_paused);
        if (i == B_FULL) full_screen(g_out == &g_win);
        break;                                               /* pencere değişmiş olabilir: öteki düğmeler bu olayı görmesin */
    }
    return dirty;
}

static int on_event(const struct zx_event *ev) {
    switch (ev->type) {
        case ZX_EV_CLOSE:    return -1;
        case ZX_EV_RESIZE:   zui_win_remap(g_out); layout(); return 1;
        case ZX_EV_KEY_DOWN: return on_key(ev);
        case ZX_EV_MOUSE_MOVE: case ZX_EV_MOUSE_DOWN: case ZX_EV_MOUSE_UP: case ZX_EV_MOUSE_WHEEL: return on_mouse(ev);
        default: return 0;
    }
}

/* ── Denetim ve ölçüm ───────────────────────────────────────────────────── */

static int speed(const char *path) {
    if (video_open(path) < 0) { printf("video: %s: %s\n", path, g_error); return 1; }
    ses_stop();
    uint32_t n = 0, bad = 0;
    int t0 = uptime_ms(), ms;
    for (; n < g_avi.video.n && uptime_ms() - t0 < 10000; n++) bad += show(n) < 0;
    ms = uptime_ms() - t0;
    printf(tr("%s: %ux%u, %u frames read in %d ms, %u damaged; needs %u, can do %u frames per second\n"), g_name, g_avi.w, g_avi.h, n, ms, bad,
           (g_avi.rate + g_avi.scale / 2) / g_avi.scale, n * 1000u / (uint32_t)(ms ? ms : 1));
    video_close();
    return bad != 0;
}

/* Ortadaki pikselin baskın rengi: 0 kırmızı, 1 yeşil, 2 mavi */
static int color(void) {
    if (!g_img.pixels) return -1;
    uint32_t p = g_img.pixels[g_img.h / 2 * g_img.pitch + g_img.w / 2];
    int r = (int)(p >> 16 & 255), g = (int)(p >> 8 & 255), b = (int)(p & 255);
    return r > g + 80 && r > b + 80 ? 0 : g > r + 80 && g > b + 80 ? 1 : b > r + 80 && b > g + 80 ? 2 : -1;
}

static int peak(uint32_t frames) {
    static int16_t out[480 * 2];
    int top = 0;
    for (uint32_t n = 0; n < frames; n += 480) {
        ses_test_mix(out, 480);
        for (int i = 0; i < 960; i++) if (out[i] > top) top = out[i];
    }
    return top;
}

static int self_test(void) {
    char path[ZX_PATH_MAX];
    int ok = sec_data_dir(path, sizeof(path) - 12) == 0;
    strcat(path, "/deneme.avi");
    app_check(avi_muldiv(4000000000u, 3000, 4000) == 3000000000u && avi_muldiv(7, 1, 2) == 3 && avi_muldiv(1, 1, 0) == 0xFFFFFFFFu && avi_muldiv(0xFFFFFFFFu, 2, 1) == 0xFFFFFFFFu,
              "video: zaman hesabi tasmaz");
    app_check(ok && ses_init(0) == 0 && test_make(path, 1) == 0 && video_open(path) == 0 && g_avi.w == 32 && g_avi.h == 24 && g_avi.video.n == TEST_FRAMES &&
              duration() == TEST_FRAMES * 100 && g_avi.audio_bytes == TEST_FRAMES * 1600, "video: AVI basligi ve dizini okundu");
    pause(1);
    ok = show(0) == 0 && color() == 0 && show(TEST_FRAMES / 2) == 0 && color() == 1 && show(TEST_FRAMES - 1) == 0 && color() == 2;
    app_check(ok, "video: kareler dogru renkte acildi (standart tablo eklendi)");
    app_check(avi_at(&g_avi, 0) == 0 && avi_at(&g_avi, 99) == 0 && avi_at(&g_avi, 100) == 1 && avi_at(&g_avi, 2950) == 29, "video: ana gelen kare");
    ses_start(&g_avi, 0);
    int quiet = peak(38400);                                 /* 0,8 sn: sessiz bölüm */
    ses_start(&g_avi, 1200);
    int loud = peak(24000);
    ses_start(&g_avi, 2900);
    peak(9600);
    int16_t end[2];
    app_check(quiet < 200 && loud > 2000 && !ses_note()[0] && ses_test_mix(end, 1) == 0, "video: ses goruntuyle ayni yerden baslar, sonunda biter");
    ses_stop();

    seek(1500);
    app_check(advance() == 1 && g_shown == 15 && color() == 1 && advance() == 0, "video: duraklatilmisken sarilan yerin karesi gosterilir");
    seek(99999);
    app_check(position() == 2900 && advance() == 1 && color() == 2, "video: sondan oteye sarilmaz");
    pause(0);
    ses_stop();                                              /* sessiz: saat bilgisayarın saatidir */
    seek(2700);
    ses_stop();
    int t0 = uptime_ms(), r = 0, frames = 0;
    while (r != 2 && uptime_ms() - t0 < 3000) { r = advance(); frames += r == 1; sleep(5); }
    t0 = uptime_ms() - t0;
    app_check(r == 2 && frames >= 2 && frames <= 3 && t0 >= 250 && t0 < 900 && g_ended && g_paused, "video: gercek hizinda oynayip sonunda durur");

    app_check(test_make(path, 0) == 0 && video_open(path) == 0 && g_avi.video.n == TEST_FRAMES && g_avi.audio_bytes == TEST_FRAMES * 1600, "video: dizini olmayan dosya taranarak acilir");
    struct zx_rect box = place(320, 100), tall = place(100, 320);
    app_check(box.h == 100 && box.w == 133 && box.x == 93 && tall.w == 100 && tall.h == 75 && tall.y == 122, "video: en boy orani korunur");
    video_close();
    app_check(test_ahead(path), "video: onden okuma: veri bellekten ve dogru gelir, birakilinca diskten");
    app_check(test_damage(path), "video: bozuk ve yarim dosyalar cokertmez");
    int fd = creat(path);
    if (fd >= 0) { write(fd, "\0\0\0 ftypisom", 12); close(fd); }
    app_check(video_open(path) == AVI_ERR_FORMAT && g_error[0] && !g_open && video_open("/disk/fat0/yok.avi") == AVI_ERR_IO, "video: MP4 ve olmayan dosya bildirilir");
    unlink(path);
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (ses_init(1) < 0) { printf("video: out of memory\n"); return 1; }
    if (argc > 2 && !strcmp(argv[1], "speed")) return speed(argv[2]);

    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_win_open(&g_win, APP_NAME, ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 640, 404, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("video: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 560, 240);
    layout();
    if (argc > 1) start(argv[1]);
    else to_list();
    draw();

    for (int drawn = uptime_ms(), bar = 1;;) {
        struct zx_event ev;
        int dirty = 0, r = zui_win_poll(g_out, &ev, next_wait());
        if (r < 0) break;
        for (; r == 1; r = zui_win_poll(g_out, &ev, 0)) {
            int e = on_event(&ev);
            if (e < 0) goto done;
            dirty |= e;
        }
        if (g_out == &g_big) while (zui_win_poll(&g_win, &ev, 0) == 1) if (ev.type == ZX_EV_CLOSE) goto done;
        int step = advance();
        /* Yeni karede yalnızca görüntü çizilir; saat ve çubuk saniyede iki kez */
        if (step || dirty || bar != bar_shown() || (g_open && !g_paused && uptime_ms() - drawn >= 500)) {
            if (step == 1 && !dirty && bar == bar_shown() && uptime_ms() - drawn < 500 && !(g_out == &g_big && bar)) {
                draw_picture();
                zui_win_present_rect(g_out, 0, 0, g_out->surf.w, g_out->surf.h - (g_out == &g_win ? BAR_H : 0));
                continue;
            }
            bar = bar_shown();
            drawn = uptime_ms();
            draw();
        }
    }
done:
    video_close();
    if (g_out == &g_big) zui_win_close(&g_big);
    zui_win_close(&g_win);
    return 0;
}
