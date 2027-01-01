/* =============================================================================
 * ZeruX OS — Linux programının penceresi
 * File: user_apps/apps/linuxekran/main.c
 * =============================================================================
 * linuxekran program [argümanlar]   /linux içindeki bir X programını ZeruX penceresinde açar
 *                                   (linuxekran /usr/bin/firefox)
 * linuxekran test                   penceresiz denetim (systest çağırır)
 *
 * Programı ve X sunucusunu xbridge.elf başlatır (user_apps/linux/xbridge.c). Görüntü ortak bellektedir:
 * köprü "şu satırlar değişti" der, burada pencereye kopyalanır. Tuş ve fare aynı yoldan geri gider.
 * Boruların biçimi: user_apps/include/xbridge.h
 */
#include "apptest.h"
#include "errno.h"
#include "fcntl.h"
#include "lang.h"
#include "poll.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "sys/mman.h"
#include "syscall.h"
#include "xbridge.h"
#include "zui.h"

#define BRIDGE    "/disk/fat0/bin/xbridge.elf"
#define WIN_W     1100
#define WIN_H     760
#define TOP       44
#define ARGS_MAX  24
#define TICK_MS   8                      /* pencere olaylarına bakma aralığı: kare gelince beklenmez */
#define SIZE_MS   150                    /* pencere çekilirken her boy için ekran yeniden kurulmasın */

static zui_window_t g_win, g_big, *g_view = &g_win;          /* g_big: tam ekran penceresi */
static int          g_to = -1, g_from = -1, g_closing;
static uint32_t    *g_pix;
static int          g_w, g_h;            /* ortak bellekteki görüntünün boyu; 0: daha kare yok */
static int          g_sized_ms, g_resize, g_starting = 1;
static const char  *g_note;
static char         g_title[ZX_WIN_TITLE_MAX];

static int tell(uint32_t type, int a, int b, int c) {
    struct xb_msg m = { type, a, b, c };
    return write(g_to, &m, sizeof(m)) == (int)sizeof(m) ? 0 : -1;
}

static int take(void *to, int n) {
    for (int at = 0, r; at < n; at += r) if ((r = read(g_from, (char *)to + at, n - at)) <= 0) return -1;
    return 0;
}

/* Pencere olayının iletisi; gönderilecek bir şey yoksa 0 */
static int translate(const struct zx_event *ev, struct xb_msg *m) {
    *m = (struct xb_msg){ 0, ev->a, ev->b, (int32_t)ev->mods };
    switch (ev->type) {
        case ZX_EV_KEY_DOWN:    m->type = XB_KEY; break;
        case ZX_EV_KEY_UP:      m->type = XB_KEY_UP; break;
        case ZX_EV_MOUSE_MOVE:  m->type = XB_MOVE; m->a = ev->x; m->b = ev->y; break;
        case ZX_EV_MOUSE_DOWN:  m->type = XB_BUTTON; m->b = 1; break;
        case ZX_EV_MOUSE_UP:    m->type = XB_BUTTON; m->b = 0; break;
        case ZX_EV_MOUSE_WHEEL: m->type = XB_WHEEL; break;
        case ZX_EV_FOCUS:       if (!ev->a) { m->type = XB_KEY_UP; m->a = m->b = m->c = 0; } break;      /* basılı tuş asılı kalmasın */
    }
    return m->type != 0;
}

/* Kutuyu iki yüzeye de sığdırır; boşsa 0 */
static int clip(struct zx_rect *r, int sw, int sh, int dw, int dh) {
    int w = sw < dw ? sw : dw, h = sh < dh ? sh : dh;
    int x1 = r->x + r->w < w ? r->x + r->w : w, y1 = r->y + r->h < h ? r->y + r->h : h;
    if (r->x < 0) r->x = 0;
    if (r->y < 0) r->y = 0;
    r->w = x1 - r->x;
    r->h = y1 - r->y;
    return r->w > 0 && r->h > 0;
}

static void show(struct zx_rect r) {
    zui_surface_t *s = &g_view->surf;
    if (!s->pixels || !clip(&r, g_w, g_h, s->w, s->h)) return;
    for (int y = r.y; y < r.y + r.h; y++) memcpy(s->pixels + y * s->pitch + r.x, g_pix + y * g_w + r.x, (size_t)r.w * 4);
    zui_win_present_rect(g_view, r.x, r.y, r.w, r.h);
}

/* Bütün pencere: görüntü yoksa not, görüntüden büyükse kalan yer boş */
static void paint(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_view->surf;
    zui_clear(s, t->bg_deep);
    if (g_note) zui_draw_text_over(s, (s->w - zui_text_width(g_note)) / 2, s->h / 2 - 8, g_note, t->text);
    zui_win_present(g_view);
    if (!g_note) show((struct zx_rect){ 0, 0, g_w, g_h });
}

static void full_screen(int on) {
    if (on == (g_view == &g_big)) return;
    if (on) {
        if (zui_win_open(&g_big, g_title, 0, 0, 640, 480, ZX_WIN_FLAG_FULLSCREEN, ZX_WIN_LAYER_NORMAL) < 0) return;
        g_view = &g_big;
    } else {
        zui_win_close(&g_big);
        g_view = &g_win;
        zwin_focus(g_win.id);
    }
    paint();
    tell(XB_RESIZE, g_view->surf.w, g_view->surf.h, 0);
}

static void set_title(const char *text) {
    int n = 0;
    while (*text) {
        int len = (int)(zui_utf8_skip(text, 1) - text);
        int dash = !strncmp(text, "\xE2\x80\x94", 3) || !strncmp(text, "\xE2\x80\x93", 3);      /* uzun çizgi ZeruX yazı tipinde yok */
        if (len < 1 || n + len >= ZX_WIN_TITLE_MAX) break;
        if (dash) g_title[n++] = '-';
        else { memcpy(g_title + n, text, (size_t)len); n += len; }
        text += len;
    }
    g_title[n] = '\0';
    zwin_set_title(g_win.id, g_title);
}

static const char *why(int code) {
    return code == XB_NO_SERVER ? tr("The X server (/usr/bin/Xvfb) could not be started.")
         : code == XB_NO_PROGRAM ? tr("The Linux program was not found.") : tr("The X server lacks a needed extension.");
}

/* Köprüden bir ileti. 0 | -1: köprü kapandı */
static int on_message(void) {
    struct xb_msg m;
    char text[XB_TITLE_MAX + 1];
    if (take(&m, sizeof(m)) < 0) return -1;
    switch (m.type) {
        case XB_SIZE:  g_w = m.a; g_h = m.b; break;
        case XB_FRAME:
            if (g_note) { g_note = 0; paint(); }
            else show((struct zx_rect){ m.c & 0xFFFF, m.a, m.c >> 16, m.b });
            return tell(XB_SHOWN, 0, 0, 0);
        case XB_TITLE:
            if (m.a < 0 || m.a > XB_TITLE_MAX || take(text, m.a) < 0) return -1;
            text[m.a] = '\0';
            set_title(text);
            break;
        case XB_FULL:  full_screen(m.a); break;
        case XB_FAIL:  g_starting = 0; g_note = why(m.a); g_w = g_h = 0; paint(); break;
    }
    return 0;
}

/* Bekleyen pencere olayları. Farenin yalnızca son yeri gider. 0 | -1: pencere kapandı */
static int on_events(void) {
    struct zx_event ev;
    struct xb_msg m, move = { 0 };
    int r;
    while ((r = zui_win_poll(g_view, &ev, 0)) == 1) {
        if (ev.type == ZX_EV_CLOSE) {
            if (g_note || g_closing++) return -1;            /* ikinci istekte program beklenmez */
            tell(XB_CLOSE, 0, 0, 0);
            continue;
        }
        if (ev.type == ZX_EV_RESIZE) { zui_win_remap(g_view); paint(); g_resize = 1; g_sized_ms = uptime_ms(); continue; }
        if (!translate(&ev, &m)) continue;
        if (m.type == XB_MOVE) { move = m; continue; }
        if (move.type) { tell(XB_MOVE, move.a, move.b, move.c); move.type = 0; }
        if (m.type == XB_BUTTON || m.type == XB_WHEEL) tell(XB_MOVE, ev.x, ev.y, m.c);
        tell(m.type, m.a, m.b, m.c);
    }
    if (move.type) tell(XB_MOVE, move.a, move.b, move.c);
    if (g_resize && uptime_ms() - g_sized_ms >= SIZE_MS) {
        g_resize = 0;
        tell(XB_RESIZE, g_view->surf.w, g_view->surf.h, 0);
    }
    return r < 0 ? -1 : 0;
}

/* Köprüyü başlatır. 0 | -1 (errno) */
static int start(int argc, char **argv, int max_w, int max_h) {
    static char num[5][12];
    const char *av[ARGS_MAX + 7] = { BRIDGE };
    int in[2], out[2], keep[2], fd = memfd_create("ekran", 0);
    long size = (long)max_w * max_h * 4;
    if (argc > ARGS_MAX) { errno = E2BIG; return -1; }
    if (fd < 0 || ftruncate(fd, size) < 0) return -1;
    g_pix = mmap(0, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (g_pix == MAP_FAILED || pipe2(in, O_CLOEXEC) < 0 || pipe2(out, O_CLOEXEC) < 0) return -1;
    const int v[5] = { fd, max_w, max_h, g_win.surf.w, g_win.surf.h };
    for (int i = 0; i < 5; i++) { snprintf(num[i], sizeof(num[i]), "%d", v[i]); av[i + 1] = num[i]; }
    for (int i = 0; i < argc; i++) av[i + 6] = argv[i];
    /* Çocuğun standart girdi ve çıktısı */
    for (int i = 0; i < 2; i++) keep[i] = fcntl(i, F_DUPFD_CLOEXEC, 3);
    dup2(in[0], 0);
    dup2(out[1], 1);
    int pid = spawn(BRIDGE, av), e = errno;
    for (int i = 0; i < 2; i++) if (keep[i] >= 0) { dup2(keep[i], i); close(keep[i]); }
    close(in[0]); close(out[1]); close(fd);
    g_to = in[1];
    g_from = out[0];
    errno = e;
    return pid < 0 ? -1 : 0;
}

static int self_test(void) {
    struct xb_msg m;
    struct zx_event key = { .type = ZX_EV_KEY_DOWN, .b = 0x11F, .mods = ZX_MOD_SHIFT }, out = { .type = ZX_EV_FOCUS, .a = 0, .mods = ZX_MOD_CTRL };
    struct zx_event up = { .type = ZX_EV_MOUSE_UP, .a = ZX_BTN_RIGHT, .b = 7 }, size = { .type = ZX_EV_RESIZE };
    app_check(translate(&key, &m) && m.type == XB_KEY && m.b == 0x11F && m.c == ZX_MOD_SHIFT && translate(&up, &m) && m.type == XB_BUTTON &&
              m.a == ZX_BTN_RIGHT && !m.b && !translate(&size, &m), "linuxekran: tus ve dugme iletisi");
    app_check(translate(&out, &m) && m.type == XB_KEY_UP && !m.a && !m.b && !m.c, "linuxekran: odak gidince basili tuslar birakilir");
    struct zx_rect in = { -5, 10, 100, 100 }, off = { 300, 0, 10, 10 };
    app_check(clip(&in, 80, 60, 200, 50) && in.x == 0 && in.y == 10 && in.w == 80 && in.h == 40 && !clip(&off, 200, 200, 400, 400),
              "linuxekran: kutu goruntuden ve pencereden tasmaz");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "test")) return self_test();
    if (argc < 2) { printf(tr("Usage: linuxekran <program> [arguments]   (an X program under /linux)\n")); return 1; }

    zui_theme_load_cfg(ZUI_THEME_PATH);
    struct zx_screen_info si;
    if (zwin_get_screen(&si) < 0) { printf("linuxekran: %s\n", strerror(errno)); return 1; }
    const char *name = strrchr(argv[1], '/');
    strncpy(g_title, name ? name + 1 : argv[1], sizeof(g_title) - 1);
    /* Üst çubuğun altı; büyük ekranda ortada */
    int w = (int)si.width - 24 < WIN_W ? (int)si.width - 24 : WIN_W, h = (int)si.height - TOP - 36 < WIN_H ? (int)si.height - TOP - 36 : WIN_H;
    if (zui_win_open(&g_win, g_title, ((int)si.width - w) / 2, TOP, w, h, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("linuxekran: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 320, 240);
    g_note = tr("Starting...");
    paint();
    if (start(argc - 1, argv + 1, (int)si.width, (int)si.height) < 0) { g_note = strerror(errno); paint(); }

    for (int alive = g_to >= 0;;) {
        struct pollfd f = { g_from, POLLIN, 0 };
        if (poll(&f, alive, TICK_MS) > 0 && on_message() < 0) {
            if (!g_note || g_closing) break;                 /* program kapandı */
            alive = 0;
            if (g_starting) { g_note = tr("The Linux program closed before opening a window."); paint(); }
        }
        if (on_events() < 0) break;
    }
    zui_win_close(&g_big);
    zui_win_close(&g_win);
    return 0;
}
