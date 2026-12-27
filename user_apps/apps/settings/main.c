/* =============================================================================
 * ZeruX OS — Ayarlar
 * File: user_apps/apps/settings/main.c
 * =============================================================================
 * settings [ag|ses|kullanici]   pencereyi o bölümde açar; zaten açıksa öne getirip bölümü değiştirir
 * settings test       penceresiz denetim (systest çağırır)
 * settings dns        bağlantı sınaması: çıkış kodu 0 = ad çözüldü (Ağ bölümü başlatır, pencere donmasın diye)
 *
 * Klavye: yukarı/aşağı bölüm, Esc kapatır; Ses bölümünde sol/sağ düzey, M sessiz.
 */
#include "settings.h"
#include "apptest.h"
#include "errno.h"
#include "net.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"

#define TITLE   "Ayarlar"
#define BIN_DIR "/disk/fat0/bin/"
#define NAV_W   150
#define NAV_H   36
#define PAGES_N 3

static const page_t *const PAGES[PAGES_N] = { &PAGE_NET, &PAGE_SOUND, &PAGE_USERS };

static zui_window_t g_win;
static int          g_page, g_child;
static void       (*g_done)(int);
static char         g_wish[ZX_PATH_MAX];                     /* ikinci kopyanın istediği bölümü yazdığı dosya */

/* ── Bölümlerin kullandıkları ───────────────────────────────────────────── */

int32_t row(zui_surface_t *s, int32_t y, const char *name, const char *value) {
    const zui_theme_t *t = zui_theme_get();
    zui_draw_text_over(s, PAGE_X, y, name, t->text_dim);
    zui_draw_text_clipped(s, PAGE_X + 196, y, PAGE_W - 196, value, t->text, 0, t->bg);
    return y + ROW_H;
}

void status(zui_surface_t *s, uint32_t color, const char *text) {
    zui_fill_circle(s, PAGE_X + 6, 62, 5, color);
    zui_draw_text_clipped(s, PAGE_X + 20, 54, PAGE_W - 20, text, zui_theme_get()->white, 0, 0);
}

void note(zui_surface_t *s, const char *text, uint32_t color) {
    zui_draw_text_clipped(s, PAGE_X, 360, PAGE_W, text, color, 0, 0);
}

int run_child(const char *program, const char *arg, void (*done)(int)) {
    char path[64];
    if (g_child > 0) return -1;
    snprintf(path, sizeof(path), BIN_DIR "%s", program);
    const char *av[] = { path, arg, 0 };
    g_child = spawn(path, av);
    g_done = done;
    return g_child;
}

/* ── Pencere ────────────────────────────────────────────────────────────── */

static int page_of(const char *id) {
    for (int i = 0; i < PAGES_N; i++) if (!strcmp(PAGES[i]->id, id)) return i;
    return -1;
}

static int nav_hit(int32_t x, int32_t y) {
    int i = (y - 12) / NAV_H;
    return x >= 8 && x < NAV_W - 8 && y >= 12 && i < PAGES_N ? i : -1;
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    zui_clear(s, t->bg);
    zui_fill_rect(s, 0, 0, NAV_W, s->h, t->panel);
    zui_fill_rect(s, NAV_W, 0, 1, s->h, t->border);
    for (int i = 0; i < PAGES_N; i++) {
        int32_t y = 12 + i * NAV_H;
        if (i == g_page) {
            zui_fill_round_rect(s, 8, y, NAV_W - 16, NAV_H - 4, 4, t->raised);
            zui_fill_rect(s, 8, y + 6, 3, NAV_H - 16, t->accent_hi);
        }
        zui_draw_text_over(s, 22, y + 8, PAGES[i]->title, i == g_page ? t->white : t->text);
    }
    zui_draw_text_over(s, PAGE_X, 16, PAGES[g_page]->title, t->accent_hi);
    zui_fill_rect(s, PAGE_X, 40, PAGE_W, 1, t->border);
    PAGES[g_page]->draw(s);
    zui_win_present(&g_win);
}

static void go(int page) {
    if (page < 0 || page >= PAGES_N) return;
    if (page != g_page) PAGES[page]->init();
    g_page = page;
    PAGES[page]->refresh();
}

/* ── Tek kopya ──────────────────────────────────────────────────────────── */

/* Açık bir Ayarlar penceresi varsa ona bölümü bildirip öne getirir. 1 = bu kopya kapanmalı */
static int hand_over(const char *page) {
    static struct zx_win_info w[ZX_WIN_MAX];
    int n = zwin_list(w, ZX_WIN_MAX);
    for (int i = 0; i < n; i++) {
        if (w[i].layer != ZX_WIN_LAYER_NORMAL || strcmp(w[i].title, TITLE)) continue;
        int fd = page ? creat(g_wish) : -1;
        if (fd >= 0) { write(fd, page, strlen(page)); close(fd); }
        return zwin_focus(w[i].id) == 0;
    }
    return 0;
}

/* İkinci kopyanın isteği varsa o bölüme geçer */
static int take_wish(void) {
    char id[16];
    int fd = open(g_wish, O_RDONLY);
    if (fd < 0) return 0;
    int n = read(fd, id, sizeof(id) - 1);
    close(fd);
    unlink(g_wish);
    id[n > 0 ? n : 0] = '\0';
    go(page_of(id));
    return 1;
}

/* Tuşu önce bölüm görür: formda oklar kutu değiştirir, Esc formu kapatır */
static int on_event(const struct zx_event *ev) {
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && nav_hit(ev->x, ev->y) >= 0) { go(nav_hit(ev->x, ev->y)); return 1; }
    if (PAGES[g_page]->event(ev)) return 1;
    if (ev->type != ZX_EV_KEY_DOWN) return 0;
    if (ev->a == ZX_KEY_ESC)  return -1;
    if (ev->a == ZX_KEY_UP)   { go(g_page - 1); return 1; }
    if (ev->a == ZX_KEY_DOWN) { go(g_page + 1); return 1; }
    return 0;
}

static int self_test(void) {
    net_info_t net;
    sound_info_t snd;
    app_check(page_of("ag") == 0 && page_of("ses") == 1 && page_of("kullanici") == 2 && page_of("yok") < 0 && page_of("") < 0, "settings: bolum adlari");
    app_check(nav_hit(20, 13) == 0 && nav_hit(20, 13 + NAV_H) == 1 && nav_hit(20, 12 + PAGES_N * NAV_H) < 0 && nav_hit(20, 5) < 0 &&
              nav_hit(NAV_W, 20) < 0, "settings: bolum listesi tiklamasi");
    app_check(net_info(&net) == 0 && sound_info(&snd) == 0 && snd.volume >= 0 && snd.volume <= 100, "settings: ag ve ses durumu okunuyor");

    zui_surface_t *s = zui_image_create(WIN_W, WIN_H);
    int ok = s != 0;
    for (int i = 0; ok && i < PAGES_N; i++) {                /* her bölüm çizilebilmeli ve boş olmamalı */
        int marks = 0;
        zui_clear(s, 0);
        PAGES[i]->init();
        PAGES[i]->refresh();
        PAGES[i]->draw(s);
        for (int32_t k = 0; k < WIN_W * WIN_H; k++) marks += s->pixels[k] != 0;
        ok = marks > 1500;
    }
    zui_image_destroy(s);
    app_check(ok, "settings: butun bolumler ciziliyor");

    static form_t f;
    struct zx_event ev = { .type = ZX_EV_KEY_DOWN, .a = ZX_KEY_TAB }, a = { .type = ZX_EV_KEY_DOWN, .a = 'a', .b = 'a' }, enter = { .type = ZX_EV_KEY_DOWN, .a = ZX_KEY_ENTER };
    form_clear(&f, 100);
    form_add(&f, "1", "", 0, "");
    form_add(&f, "2", "", 1, "");
    ok = form_event(&f, &a) == 1 && form_event(&f, &ev) == 1 && form_event(&f, &a) == 1 && form_event(&f, &a) == 1 && form_event(&f, &ev) == 1 &&
         form_event(&f, &a) == 1 && form_event(&f, &enter) == 2;
    app_check(ok && !strcmp(f.box[0].text, "aa") && !strcmp(f.box[1].text, "aa"), "settings: formda Tab kutudan kutuya gecer");

    int fd = creat(g_wish);
    ok = fd >= 0 && write(fd, "ses", 3) == 3 && close(fd) == 0 && take_wish() && g_page == 1 && !take_wish();
    app_check(ok, "settings: acik pencereye bolum istegi iletiliyor");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    const char *arg = argc > 1 ? argv[1] : 0;
    uint32_t addr;
    if (arg && !strcmp(arg, "dns")) return net_resolve("example.com", &addr) < 0;
    if (sec_data_dir(g_wish, sizeof(g_wish) - 8) < 0) g_wish[0] = '\0';
    strcat(g_wish, "/bolum");
    if (arg && !strcmp(arg, "test")) return self_test();
    if (hand_over(arg)) return 0;

    unlink(g_wish);
    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_win_open(&g_win, TITLE, ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, WIN_W, WIN_H, ZX_WIN_FLAG_NO_RESIZE, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("settings: pencere acilamadi: %s\n", strerror(errno));
        return 1;
    }
    for (int i = 0; i < PAGES_N; i++) PAGES[i]->init();
    int page = arg ? page_of(arg) : 0;
    go(page < 0 ? 0 : page);
    draw();

    for (int last = uptime_ms();;) {
        struct zx_event ev;
        int dirty = 0, st, r = zui_win_poll(&g_win, &ev, 100);
        if (r < 0) break;
        for (; r == 1; r = zui_win_poll(&g_win, &ev, 0)) {
            int e = ev.type == ZX_EV_CLOSE ? -1 : ev.type == ZX_EV_FOCUS ? take_wish() : on_event(&ev);
            if (e < 0) goto done;
            dirty |= e;
        }
        if (g_child > 0 && wait_nohang(g_child, &st) == g_child) { g_child = 0; g_done(st); dirty = 1; }
        if (uptime_ms() - last >= 1000) { last = uptime_ms(); take_wish(); PAGES[g_page]->refresh(); dirty = 1; }
        if (dirty) draw();
    }
done:
    zui_win_close(&g_win);
    return 0;
}
