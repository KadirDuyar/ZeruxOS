/* =============================================================================
 * ZeruX OS — Resim Görüntüleyici
 * File: user_apps/apps/viewer/main.c
 * =============================================================================
 * viewer [dosya]   PNG/JPEG/BMP açar; dosya verilmezse diskteki ilk resmi gösterir
 * viewer test      penceresiz denetim (systest çağırır)
 *
 * Klavye: sol/sağ önceki-sonraki resim (yakınlaştırılmış resimde kaydırır),
 * PgUp/PgDn her zaman resim değiştirir, +/- yakınlaştırır, 0 sığdırır, 1 = %100, Esc kapatır.
 * Fare: tekerlek yakınlaştırır, sürüklemek kaydırır.
 */
#include "apptest.h"
#include "dirent.h"
#include "errno.h"
#include "files.h"
#include "jpegtest.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"
#include "sys/stat.h"
#include "zui.h"

#define APP_NAME tr("Image Viewer")   /* masaüstü simgeyi pencere başlığının sonundan tanır */
#define HOME_DIR "/disk/fat0/images"
#define BAR_H    40
#define STATUS_H 26
#define MAX_PICS 256
#define ZOOM_MIN 5
#define ZOOM_MAX 800
#define PAN_STEP 48

enum { B_PREV, B_NEXT, B_OUT, B_IN, B_FIT, B_FULL, B_COUNT };

static zui_window_t   g_win;
static zui_button_t   g_btn[B_COUNT];
static zui_surface_t *g_img;
static int            g_alpha;                    /* resimde saydam piksel var */
static char g_dir[ZX_PATH_MAX];
static char g_pic[MAX_PICS][ZX_NAME_MAX];
static int  g_pics, g_cur;
static int  g_zoom;                               /* yüzde; 0 = pencereye sığdır */
static int32_t g_px, g_py;                        /* resim merkezinin görünüm merkezine uzaklığı */
static int32_t g_drag_x, g_drag_y;
static int  g_drag;

/* ── Klasördeki resimler ────────────────────────────────────────────────── */

static int pic_index(const char *name) {
    for (int i = 0; i < g_pics; i++) if (!strcasecmp(g_pic[i], name)) return i;
    return -1;
}

/* Ada göre sıralı liste */
static int pics_load(const char *dir) {
    int fd = open(dir, O_RDONLY);
    g_pics = 0;
    if (fd < 0) return -1;
    struct dirent *e;
    for (int i = 0; g_pics < MAX_PICS && (e = readdir(fd, i)); i++) {
        if (!files_is_image(e->name)) continue;
        int p = g_pics++;
        for (; p > 0 && strcasecmp(g_pic[p - 1], e->name) > 0; p--) strcpy(g_pic[p], g_pic[p - 1]);
        strncpy(g_pic[p], e->name, ZX_NAME_MAX - 1);
        g_pic[p][ZX_NAME_MAX - 1] = '\0';
    }
    close(fd);
    return g_pics;
}

static int show_pic(int i) {
    char path[ZX_PATH_MAX], title[ZX_NAME_MAX + 32];
    if (!g_pics) return -1;
    g_cur = (i + g_pics) % g_pics;                /* sondan başa döner */
    zui_image_destroy(g_img);
    g_img = 0;
    g_zoom = g_alpha = g_drag = 0;
    g_px = g_py = 0;
    int n = snprintf(path, sizeof(path), "%s%s%s", g_dir, g_dir[strlen(g_dir) - 1] == '/' ? "" : "/", g_pic[g_cur]);
    if (n < (int)sizeof(path)) g_img = zui_image_load(path);
    for (int32_t k = 0; g_img && !g_alpha && k < g_img->w * g_img->h; k++) g_alpha = (g_img->pixels[k] >> 24) != 255;
    if (g_win.surf.pixels) {
        snprintf(title, sizeof(title), "%s - %s", g_pic[g_cur], APP_NAME);
        zwin_set_title(g_win.id, title);
    }
    return g_img ? 0 : -1;
}

static int open_file(const char *path) {
    const char *slash = strrchr(path, '/');
    char name[ZX_NAME_MAX];
    if (!slash || strlen(path) >= (int)sizeof(g_dir) || strlen(slash + 1) >= (int)sizeof(name)) { errno = EINVAL; return -1; }
    strcpy(name, slash + 1);
    strcpy(g_dir, path);
    g_dir[slash == path ? 1 : slash - path] = '\0';
    if (pics_load(g_dir) < 0) return -1;
    int i = pic_index(name);
    if (i < 0) { errno = ENOENT; return -1; }
    return show_pic(i);
}

/* ── Boyut ve konum ─────────────────────────────────────────────────────── */

/* iw x ih resmin w x h alana sığdığı yüzde; küçük resim büyütülmez */
static int fit_zoom(int32_t iw, int32_t ih, int32_t w, int32_t h) {
    int zx = w * 100 / iw, zy = h * 100 / ih, z = zx < zy ? zx : zy;
    return z > 100 ? 100 : z < 1 ? 1 : z;
}

/* Kaydırma sınırı: resim alandan taştığı kadar kayar, taşmıyorsa ortada durur */
static int32_t pan_clamp(int32_t p, int32_t image, int32_t area) {
    int32_t lim = image > area ? (image - area + 1) / 2 : 0;
    return p > lim ? lim : p < -lim ? -lim : p;
}

static int32_t view_h(void) { int32_t h = g_win.surf.h - BAR_H - STATUS_H; return h < 1 ? 1 : h; }
static int zoom_now(void) { return g_zoom ? g_zoom : fit_zoom(g_img->w, g_img->h, g_win.surf.w, view_h()); }
static int32_t scaled(int32_t v, int z) { v = v * z / 100; return v < 1 ? 1 : v; }

static int zoom_next(int z, int dir) {
    int to = dir > 0 ? z + z / 4 + 1 : z - z / 5 - 1;
    if ((z < 100 && to > 100) || (z > 100 && to < 100)) to = 100;      /* gerçek boyutta dur */
    return to < ZOOM_MIN ? ZOOM_MIN : to > ZOOM_MAX ? ZOOM_MAX : to;
}

static void set_zoom(int z) {
    if (!g_img) return;
    int old = zoom_now();
    g_zoom = z;
    g_px = g_px * zoom_now() / old;
    g_py = g_py * zoom_now() / old;
}

static void pan(int32_t dx, int32_t dy) {
    if (!g_img) return;
    int z = zoom_now();
    g_px = pan_clamp(g_px + dx, scaled(g_img->w, z), g_win.surf.w);
    g_py = pan_clamp(g_py + dy, scaled(g_img->h, z), view_h());
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void draw_picture(zui_surface_t *s, const zui_theme_t *t) {
    int32_t w = s->w, h = view_h();
    zui_set_clip(s, 0, BAR_H, w, h);
    zui_fill_rect(s, 0, BAR_H, w, h, t->bg_deep);
    if (!g_img) {
        const char *msg = g_pics ? tr("Cannot open this image (8-bit PNG and 24/32-bit BMP are supported).") : tr("No images in this folder.");
        zui_draw_text_over(s, (w - zui_text_width(msg)) / 2, BAR_H + h / 2 - 8, msg, t->text_dim);
        zui_reset_clip(s);
        return;
    }
    pan(0, 0);                                    /* pencere boyutu değişmiş olabilir */
    int z = zoom_now();
    int32_t iw = scaled(g_img->w, z), ih = scaled(g_img->h, z);
    int32_t x = (w - iw) / 2 + g_px, y = BAR_H + (h - ih) / 2 + g_py;
    if (g_alpha) {                                /* saydam yerler dama deseniyle belli olsun */
        zui_set_clip(s, x > 0 ? x : 0, y > BAR_H ? y : BAR_H,
                     (x + iw < w ? x + iw : w) - (x > 0 ? x : 0),
                     (y + ih < BAR_H + h ? y + ih : BAR_H + h) - (y > BAR_H ? y : BAR_H));
        for (int32_t cy = 0; cy < h; cy += 8)
            for (int32_t cx = 0; cx < w; cx += 8)
                zui_fill_rect(s, cx, BAR_H + cy, 8, 8, ((cx ^ cy) & 8) ? t->raised : t->panel);
        zui_set_clip(s, 0, BAR_H, w, h);
    }
    zui_image_draw_scaled(s, x, y, iw, ih, g_img);
    zui_reset_clip(s);
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    char line[160];
    draw_picture(s, t);

    zui_fill_rect(s, 0, 0, s->w, BAR_H, t->panel);
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);

    int32_t fy = s->h - STATUS_H;
    zui_fill_rect(s, 0, fy, s->w, STATUS_H, t->panel);
    zui_fill_rect(s, 0, fy, s->w, 1, t->border);
    if (!g_pics)     snprintf(line, sizeof(line), "%s", g_dir);
    else if (!g_img) snprintf(line, sizeof(line), "%s   %d / %d", g_pic[g_cur], g_cur + 1, g_pics);
    else {
        char small[48] = "";
        if (g_img->file_w) snprintf(small, sizeof(small), tr(" (opened at %d x %d)"), g_img->w, g_img->h);
        snprintf(line, sizeof(line), "%s   %d x %d%s   %%%d   %d / %d", g_pic[g_cur], g_img->file_w ? g_img->file_w : g_img->w,
                 g_img->file_w ? g_img->file_h : g_img->h, small, zoom_now(), g_cur + 1, g_pics);
    }
    zui_draw_text_clipped(s, 10, fy + 5, s->w - 20, line, t->text_dim, 0, t->panel);
    zui_win_present(&g_win);
}

/* ── Olaylar ────────────────────────────────────────────────────────────── */

static void command(int id) {
    if (id == B_PREV) show_pic(g_cur - 1);
    if (id == B_NEXT) show_pic(g_cur + 1);
    if (id == B_FIT)  set_zoom(0);
    if (id == B_FULL) set_zoom(100);
    if (g_img && id == B_IN)  set_zoom(zoom_next(zoom_now(), 1));
    if (g_img && id == B_OUT) set_zoom(zoom_next(zoom_now(), -1));
}

static int on_key(const struct zx_event *ev) {
    int wide = g_img && scaled(g_img->w, zoom_now()) > g_win.surf.w;
    switch (ev->a) {
        case ZX_KEY_PGUP:  command(B_PREV); return 1;
        case ZX_KEY_PGDN:  command(B_NEXT); return 1;
        case ZX_KEY_LEFT:  if (wide) pan(PAN_STEP, 0);  else command(B_PREV); return 1;
        case ZX_KEY_RIGHT: if (wide) pan(-PAN_STEP, 0); else command(B_NEXT); return 1;
        case ZX_KEY_UP:    pan(0, PAN_STEP); return 1;
        case ZX_KEY_DOWN:  pan(0, -PAN_STEP); return 1;
        default: break;
    }
    switch (ev->b) {
        case '+': command(B_IN);   return 1;
        case '-': command(B_OUT);  return 1;
        case '0': command(B_FIT);  return 1;
        case '1': command(B_FULL); return 1;
        default:  return 0;
    }
}

static int on_event(const struct zx_event *ev) {
    if (ev->type == ZX_EV_RESIZE)   { zui_win_remap(&g_win); return 1; }
    if (ev->type == ZX_EV_KEY_DOWN) return on_key(ev);
    int in_view = ev->y >= BAR_H && ev->y < BAR_H + view_h(), dirty = 0;
    if (ev->type == ZX_EV_MOUSE_WHEEL) { command(ev->a > 0 ? B_IN : B_OUT); return 1; }
    if (ev->type == ZX_EV_MOUSE_UP) g_drag = 0;
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && in_view) {
        g_drag = 1;
        g_drag_x = ev->x;
        g_drag_y = ev->y;
        return 0;
    }
    if (ev->type == ZX_EV_MOUSE_MOVE && g_drag) {
        pan(ev->x - g_drag_x, ev->y - g_drag_y);
        g_drag_x = ev->x;
        g_drag_y = ev->y;
        return 1;
    }
    for (int i = 0; i < B_COUNT; i++) {
        int r = zui_button_event(&g_btn[i], ev);
        g_btn[i].state &= ~ZUI_STATE_FOCUSED;
        if (r == 1) command(i);
        dirty |= r;
    }
    return dirty != 0;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

/* Büyütürken yinelenen satırlar kopyalanır: her piksel yine kaynaktaki yerinden gelmeli, saydam olan zemini göstermeli */
static int stretch_ok(void) {
    static uint32_t src[5 * 4], dst[40 * 30];
    zui_surface_t a, b;
    zui_surface_wrap(&a, src, 5, 4, 5);
    zui_surface_wrap(&b, dst, 40, 30, 40);
    for (int i = 0; i < 20; i++) src[i] = (i == 7 ? 0 : 0xFF000000u) | (uint32_t)(i * 1000 + 1);
    for (int i = 0; i < 40 * 30; i++) dst[i] = (uint32_t)i;
    zui_stretch_blit(&b, 3, -2, 36, 30, &a, 0, 0, 5, 4);
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < 40; x++) {
            uint32_t want = (uint32_t)(y * 40 + x);
            if (x >= 3 && x < 39 && y < 28) {
                uint32_t p = src[((y + 2) * ((4 << 16) / 30) >> 16) * 5 + ((x - 3) * ((5 << 16) / 36) >> 16)];
                if (p >> 24) want = p & 0xFFFFFFu;
            }
            if (dst[y * 40 + x] != want) return 0;
        }
    return 1;
}

static int self_test(void) {
    app_check(stretch_ok(), "viewer: buyutulen resim piksel piksel dogru");
    app_check(open_file(HOME_DIR "/logo.png") == 0 && g_img && g_img->w == 28 && g_img->h == 28 && g_alpha,
              "viewer: logo.png acildi, boyutu ve saydamligi dogru");
    int sorted = g_pics > 1;
    for (int i = 1; i < g_pics; i++) if (strcasecmp(g_pic[i - 1], g_pic[i]) > 0) sorted = 0;
    app_check(sorted && pic_index("logo.png") == g_cur && pic_index("notes.txt") < 0, "viewer: klasordeki resimler sirali, yalnizca resimler");
    int last = g_pics - 1;
    app_check(show_pic(-1) == 0 && g_cur == last && show_pic(g_cur + 1) == 0 && g_cur == 0, "viewer: sondan basa ve bastan sona gecis");
    app_check(fit_zoom(1024, 768, 640, 480) == 62 && fit_zoom(28, 28, 640, 480) == 100 && fit_zoom(4096, 1, 20, 20) == 1,
              "viewer: sigdirma orani");
    int z = 100, up = 1;
    for (int i = 0; i < 40; i++) { int n = zoom_next(z, 1);  if (n < z) up = 0; z = n; }
    int top = z;
    for (int i = 0; i < 40; i++) { int n = zoom_next(z, -1); if (n > z) up = 0; z = n; }
    app_check(up && top == ZOOM_MAX && z == ZOOM_MIN && zoom_next(90, 1) == 100 && zoom_next(110, -1) == 100,
              "viewer: yakinlastirma sinirlari");
    app_check(pan_clamp(999, 300, 100) == 100 && pan_clamp(-999, 300, 100) == -100 && pan_clamp(50, 80, 100) == 0,
              "viewer: kaydirma siniri");

    static const char junk[] = "\x89PNG\r\n\x1a\n bozuk";
    char path[96];
    int fd = -1;
    if (sec_data_dir(path, sizeof(path) - 12) == 0) { strcat(path, "/rtest.png"); fd = creat(path); }
    int wrote = fd >= 0 && write(fd, junk, sizeof(junk)) == (int)sizeof(junk);
    if (fd >= 0) close(fd);
    app_check(wrote && open_file(path) < 0 && !g_img && g_pics == 1, "viewer: bozuk dosya reddedilir, program ayakta");
    unlink(path);
    strcpy(strrchr(path, '.'), ".JPG");
    fd = creat(path);
    wrote = fd >= 0 && write(fd, g_jpeg_base, JPEG_BASE_LEN) == JPEG_BASE_LEN;
    if (fd >= 0) close(fd);
    app_check(wrote && open_file(path) == 0 && g_img && g_img->w == 24 && g_img->h == 16 && !g_alpha, "viewer: JPEG dosyasi acildi");
    unlink(path);

    /* PNG yazıcı: düz alan, geçiş ve gürültü; açılınca piksel piksel aynı olmalı */
    strcpy(strrchr(path, '.'), ".png");
    zui_surface_t *pic = zui_image_create(317, 203), *back = 0;
    uint32_t seed = 1, same = 0;
    for (int32_t i = 0; pic && i < pic->w * pic->h; i++) {
        seed = seed * 1103515245u + 12345u;
        int32_t px = i % pic->w, py = i / pic->w;
        pic->pixels[i] = 0xFF000000u | (py < 60 ? 0x203040u : py < 130 ? (uint32_t)(px * 0x010101 / 2 + py) : seed >> 8);
    }
    if (pic && zui_png_save(path, pic) == 0) back = zui_image_load(path);
    for (int32_t i = 0; back && i < pic->w * pic->h; i++) same += back->pixels[i] == pic->pixels[i];
    struct stat st;
    app_check(back && back->w == 317 && back->h == 203 && same == 317u * 203u, "viewer: yazilan PNG acilinca piksel piksel ayni");
    zui_fill_rect(pic, 0, 0, 317, 203, 0x203040);
    app_check(zui_png_save(path, pic) == 0 && stat(path, &st) == 0 && st.st_size < 4096 && zui_png_save("/yok/a.png", pic) < 0,
              "viewer: duz resim kucuk yazilir, yazilamayan yer hata verir");
    zui_image_destroy(pic);
    zui_image_destroy(back);
    unlink(path);
    app_check(open_file(HOME_DIR "/yok.png") < 0 && open_file("logo.png") < 0, "viewer: olmayan dosya ve eksik yol reddedilir");
    return g_apptest_fail + jpeg_test() != 0;
}

int main(int argc, char **argv) {
    static const struct { const char *label; int32_t w; } B[B_COUNT] = {
        { "<", 32 }, { ">", 32 }, { "-", 32 }, { "+", 32 }, { TR_N("Fit"), 68 }, { "%100", 52 },
    };
    int32_t x = 8;
    for (int i = 0; i < B_COUNT; i++) {
        zui_button_init(&g_btn[i], i, x, 6, B[i].w, 28, tr(B[i].label), 0);
        x += B[i].w + 6;
    }
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_win_open(&g_win, APP_NAME, ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 640, 480, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("viewer: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 340, 220);
    if (argc > 1) {
        open_file(argv[1]);
    } else {
        path_home("pictures", g_dir);
        if (pics_load(g_dir) <= 0) strcpy(g_dir, HOME_DIR);
        if (pics_load(g_dir) > 0) show_pic(0);
    }
    draw();

    for (;;) {
        struct zx_event ev;
        int r = zui_win_poll(&g_win, &ev, -1), dirty = 0;
        if (r < 0) break;
        for (; r == 1; r = zui_win_poll(&g_win, &ev, 0)) {       /* biriken olaylar tek çizimde */
            if (ev.type == ZX_EV_CLOSE || (ev.type == ZX_EV_KEY_DOWN && ev.a == ZX_KEY_ESC)) {
                zui_win_close(&g_win);
                return 0;
            }
            dirty |= on_event(&ev);
        }
        if (dirty) draw();
    }
    zui_win_close(&g_win);
    return 0;
}
