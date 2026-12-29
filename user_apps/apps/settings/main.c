/* =============================================================================
 * ZeruX OS — Ayarlar
 * File: user_apps/apps/settings/main.c
 * =============================================================================
 * settings [network|sound|users|remote|devices|security|language]   pencereyi o bölümde açar; zaten açıksa öne getirip bölümü değiştirir
 * settings --yonetici BOLUM   sudo eliyle, system olarak: soldaki "Yönetici olarak" düğmesi başlatır
 * settings test       penceresiz denetim (systest çağırır)
 * settings dns        bağlantı sınaması: çıkış kodu 0 = ad çözüldü (Ağ bölümü başlatır, pencere donmasın diye)
 *
 * Klavye: yukarı/aşağı bölüm, Esc kapatır; Ses bölümünde sol/sağ düzey, M sessiz.
 */
#include "settings.h"
#include "apptest.h"
#include "errno.h"
#include "hesap.h"
#include "net.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"

#define TITLE   tr("Settings")
#define BIN_DIR "/disk/fat0/bin/"
#define NAV_W   150
#define NAV_H   36
#define PAGES_N 7

static const page_t *const PAGES[PAGES_N] = { &PAGE_NET, &PAGE_SOUND, &PAGE_USERS, &PAGE_REMOTE, &PAGE_DEVICES, &PAGE_SECURITY, &PAGE_LANG };

static zui_window_t g_win;
static int          g_page, g_child, g_reopen;
static void       (*g_done)(int);
static char         g_wish[ZX_PATH_MAX];                     /* ikinci kopyanın istediği bölümü yazdığı dosya */

/* Yönetici hesabında ayarları açan parola kutusu: pencere sudo ile yeniden başlatılır */
static zui_button_t  g_up;
static zui_textbox_t g_pass;
static int           g_can_up, g_asking, g_root;             /* root: başlatılan sudo */
static const char   *g_up_note = "";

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

void reopen(void) { g_reopen = 1; }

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
        zui_draw_text_over(s, 22, y + 8, tr(PAGES[i]->title), i == g_page ? t->white : t->text);
    }
    if (g_can_up) {
        if (g_asking) zui_textbox_draw(s, &g_pass);
        zui_draw_text_clipped(s, 10, WIN_H - 98, NAV_W - 14, g_up_note, t->warn, 0, 0);
        zui_button_draw(s, &g_up);
    }
    zui_draw_text_over(s, PAGE_X, 16, tr(PAGES[g_page]->title), t->accent_hi);
    zui_fill_rect(s, PAGE_X, 40, s->w - PAGE_X - 16, 1, t->border);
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

/* ── Yönetici olarak açma ───────────────────────────────────────────────── */

static void up_init(void) {
    hesap_t me;
    g_can_up = hesap_me(&me) == 0 && me.rol == ROL_YONETICI;
    zui_button_init(&g_up, 0, 8, WIN_H - 42, NAV_W - 16, 30, tr("As administrator"), 0);
    zui_textbox_init(&g_pass, 8, WIN_H - 76, NAV_W - 16, 28, tr("Your password"));
    g_pass.secret = 1;
}

static void up_start(void) {
    char line[HESAP_PASS_MAX + 2];
    const char *av[] = { "sudo", "-n", "settings", "--yonetici", PAGES[g_page]->id, 0 };
    if (g_root > 0) return;
    if (g_pass.len >= HESAP_PASS_MAX) { g_up_note = tr("Wrong password"); return; }
    snprintf(line, sizeof(line), "%s\n", g_pass.text);
    zui_textbox_set(&g_pass, "");
    g_root = hesap_sudo(line, av);
    memset(line, 0, sizeof(line));
    g_up_note = g_root > 0 ? tr("Please wait...") : tr("Cannot open");
}

/* 1 = yeniden çiz, 2 = bölüm görmesin */
static int up_event(const struct zx_event *ev) {
    if (!g_can_up) return 0;
    int b = zui_button_event(&g_up, ev);
    if (b == 1) {
        if (g_asking) up_start();
        else { g_asking = 1; g_pass.state |= ZUI_STATE_FOCUSED; g_up_note = ""; }
        return 2;
    }
    if (!g_asking) return b != 0;
    if (ev->type == ZX_EV_KEY_DOWN && (g_pass.state & ZUI_STATE_FOCUSED)) {
        if (ev->a == ZX_KEY_ENTER) up_start();
        else if (ev->a == ZX_KEY_ESC) { g_asking = 0; g_up_note = ""; zui_textbox_set(&g_pass, ""); }
        else zui_textbox_event(&g_pass, ev);
        return 2;
    }
    return zui_textbox_event(&g_pass, ev) || b ? 1 : 0;
}

/* sudo bitti mi (parola yanlış) ya da pencereyi açtı mı. -1 = bu pencere kapanmalı, 1 = yeniden çiz */
static int up_poll(void) {
    static struct zx_win_info w[ZX_WIN_MAX];
    int st;
    if (g_root <= 0) return 0;
    if (wait_nohang(g_root, &st) == g_root) { g_root = 0; g_up_note = tr("Wrong password"); return 1; }
    for (int i = 0, n = zwin_list(w, ZX_WIN_MAX); i < n; i++) if (w[i].owner_pid == g_root) return -1;
    return 0;
}

/* Tuşu önce bölüm görür: formda oklar kutu değiştirir, Esc formu kapatır */
static int on_event(const struct zx_event *ev) {
    if (ev->type == ZX_EV_RESIZE) { zui_win_remap(&g_win); return 1; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && nav_hit(ev->x, ev->y) >= 0) { go(nav_hit(ev->x, ev->y)); return 1; }
    int up = up_event(ev);
    if (up == 2 || PAGES[g_page]->event(ev) || up) return 1;
    if (ev->type != ZX_EV_KEY_DOWN) return 0;
    if (ev->a == ZX_KEY_ESC)  return -1;
    if (ev->a == ZX_KEY_UP)   { go(g_page - 1); return 1; }
    if (ev->a == ZX_KEY_DOWN) { go(g_page + 1); return 1; }
    return 0;
}

static int self_test(void) {
    net_info_t net;
    sound_info_t snd;
    app_check(page_of("network") == 0 && page_of("sound") == 1 && page_of("users") == 2 && page_of("remote") == 3 && page_of("yok") < 0 && page_of("") < 0, "settings: bolum adlari");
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
    struct zx_event press = { .type = ZX_EV_MOUSE_DOWN, .a = ZX_BTN_LEFT, .x = 20, .y = WIN_H - 30 }, up = { .type = ZX_EV_MOUSE_UP, .a = ZX_BTN_LEFT, .x = 20, .y = WIN_H - 30 };
    struct zx_event esc = { .type = ZX_EV_KEY_DOWN, .a = ZX_KEY_ESC }, ch = { .type = ZX_EV_KEY_DOWN, .a = 'p', .b = 'p' };
    up_init();
    int plain = !g_can_up && !up_event(&press);
    g_can_up = 1;
    up_event(&press);
    app_check(plain && up_event(&up) == 2 && g_asking && up_event(&ch) == 2 && g_pass.len == 1 && up_event(&esc) == 2 && !g_asking && !g_pass.len,
              "settings: yonetici olarak acma yalnizca yoneticide, parola kutusu");
    app_check(ok, "settings: butun bolumler ciziliyor");
    app_check(page_of("devices") == 4 && devices_test(), "settings: aygit listesi okunuyor");
    app_check(net_note_test(), "settings: kablo degisince eski baglanti sonucu silinir");

    static form_t f;
    struct zx_event ev = { .type = ZX_EV_KEY_DOWN, .a = ZX_KEY_TAB }, a = { .type = ZX_EV_KEY_DOWN, .a = 'a', .b = 'a' }, enter = { .type = ZX_EV_KEY_DOWN, .a = ZX_KEY_ENTER };
    form_clear(&f, 100);
    form_add(&f, "1", "", 0, "");
    form_add(&f, "2", "", 1, "");
    ok = form_event(&f, &a) == 1 && form_event(&f, &ev) == 1 && form_event(&f, &a) == 1 && form_event(&f, &a) == 1 && form_event(&f, &ev) == 1 &&
         form_event(&f, &a) == 1 && form_event(&f, &enter) == 2;
    app_check(ok && !strcmp(f.box[0].text, "aa") && !strcmp(f.box[1].text, "aa"), "settings: formda Tab kutudan kutuya gecer");

    int fd = creat(g_wish);
    ok = fd >= 0 && write(fd, "sound", 5) == 5 && close(fd) == 0 && take_wish() && g_page == 1 && !take_wish();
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
    int root = arg && !strcmp(arg, "--yonetici");
    if (root) arg = argc > 2 ? argv[2] : 0;
    if (!root && hand_over(arg)) return 0;

    unlink(g_wish);
    zui_theme_load_cfg(ZUI_THEME_PATH);
    char title[ZX_WIN_TITLE_MAX];
    snprintf(title, sizeof(title), root ? "%s (system)" : "%s", TITLE);
    if (zui_win_open(&g_win, title, ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, WIN_W, WIN_H, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("settings: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, WIN_W, WIN_H);
    for (int i = 0; i < PAGES_N; i++) PAGES[i]->init();
    up_init();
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
        int up = up_poll();
        if (up < 0) break;
        dirty |= up;
        if (g_child > 0 && wait_nohang(g_child, &st) == g_child) { g_child = 0; g_done(st); dirty = 1; }
        if (uptime_ms() - last >= 1000) { last = uptime_ms(); take_wish(); PAGES[g_page]->refresh(); dirty = 1; }
        if (g_reopen) break;
        if (dirty) draw();
    }
done:
    zui_win_close(&g_win);
    if (g_reopen) {                                          /* dil değişti: bütün metinler baştan */
        const char *av[] = { "settings", root ? "--yonetici" : PAGE_LANG.id, root ? PAGE_LANG.id : 0, 0 };
        execv(BIN_DIR "settings.elf", av);
    }
    return 0;
}
