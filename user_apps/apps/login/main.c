/* =============================================================================
 * ZeruX OS — Giriş ekranı ve oturum yöneticisi
 * File: user_apps/apps/login/main.c
 * =============================================================================
 * init başlatır (cfg/services.cfg, "desktop" servisi). Hesap seçilir, parola denetlenir, masaüstü o
 * hesabın kimliğiyle açılır; oturum kapanınca kalan programlar kapatılıp giriş ekranına dönülür.
 *
 * Tek hesap system ise ve parolası yoksa açılışta doğrudan girilir: parola koymak ya da hesap
 * açmak giriş ekranını getirir. cfg/giris.cfg (OTOMATIK=ad) açılışta o hesabı parola sormadan açar.
 *
 *   login                 init başlatır
 *   login --session AD    iç kullanım: hesaba geçer ve masaüstüne dönüşür
 *   login test            denetim (systest çağırır)
 */
#include "apptest.h"
#include "errno.h"
#include "hesap.h"
#include "kctl.h"
#include "lang.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"
#include "zui.h"
#include <sys/stat.h>

#define BIN_DIR  "/disk/fat0/bin/"
#define CARD_W   360
#define CARD_H   372
#define ROWS     5                       /* aynı anda görünen hesap */
#define ROW_H    36
#define LIST_Y   72
#define ARM_MS   3000
#define CRASH_MS 10000                   /* bundan kısa süren oturum çökme sayılır */

enum { B_LOGIN, B_RESTART, B_OFF, B_COUNT };

static zui_window_t   g_win;
static zui_surface_t *g_wall;
static zui_textbox_t  g_pass;
static zui_button_t   g_btn[B_COUNT];
static hesap_t        g_list[HESAP_MAX];
static int            g_count, g_sel, g_top, g_locked;       /* locked: seçili hesabın parolası var */
static int            g_armed = -1, g_armed_ms;
static int32_t        g_cx, g_cy;                            /* kartın köşesi */
static char           g_msg[80];

/* ── Ekran ──────────────────────────────────────────────────────────────── */

static void layout(int32_t sw, int32_t sh) {
    g_cx = (sw - CARD_W) / 2;
    g_cy = (sh - CARD_H) / 2;
    zui_textbox_init(&g_pass, g_cx + 24, g_cy + 264, CARD_W - 48, 30, tr("Password"));
    g_pass.secret = 1;
    g_pass.state = ZUI_STATE_FOCUSED;
    zui_button_init(&g_btn[B_LOGIN], B_LOGIN, g_cx + 24, g_cy + 304, CARD_W - 48, 32, tr("Sign in"), 1);
    zui_button_init(&g_btn[B_RESTART], B_RESTART, sw - 280, sh - 48, 146, 32, tr("Restart"), 0);
    zui_button_init(&g_btn[B_OFF], B_OFF, sw - 122, sh - 48, 106, 32, tr("Shut down"), 0);
}

static int row_at(int32_t x, int32_t y) {
    int i = (y - g_cy - LIST_Y) / ROW_H;
    return x >= g_cx + 24 && x < g_cx + CARD_W - 24 && y >= g_cy + LIST_Y && i < ROWS && g_top + i < g_count ? g_top + i : -1;
}

static void pick(int i) {
    if (i < 0 || i >= g_count) return;
    if (i != g_sel) g_msg[0] = '\0';
    g_sel = i;
    if (i < g_top) g_top = i;
    if (i >= g_top + ROWS) g_top = i - ROWS + 1;
    g_locked = hesap_has_password(g_list[i].ad);
    zui_textbox_set(&g_pass, "");
}

/* Ekranda görünen hesaplar: parolalı yönetici varsa system yoktur, ona yalnızca sudo ile geçilir */
static int visible(hesap_t *out) {
    int n = hesap_list(out, HESAP_MAX);
    if (hesap_direct(HESAP_SYSTEM)) return n;
    memmove(out, out + 1, sizeof(*out) * (n - 1));
    return n - 1;
}

static void load(void) {
    char was[ZX_USER_MAX] = "";
    if (g_count) strcpy(was, g_list[g_sel].ad);
    g_count = visible(g_list);
    g_sel = g_top = 0;
    int at = 0;
    for (int i = 0; i < g_count; i++) if (!strcmp(g_list[i].ad, was)) at = i;
    pick(at);
}

static const char *kind_text(int rol) { return rol == ROL_SYSTEM ? tr("System") : rol == ROL_YONETICI ? tr("Administrator") : tr("Standard"); }

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    /* zui_blit değil: ölçeklenmiş resmin saydamlık baytı 0'dır, görünmez sayılırdı */
    if (g_wall) for (int32_t y = 0; y < s->h; y++) memcpy(s->pixels + y * s->pitch, g_wall->pixels + y * g_wall->pitch, s->w * 4);
    else        zui_gradient_rect(s, 0, 0, s->w, s->h, t->bg_deep, t->bg, 1);
    zui_fill_round_rect(s, g_cx, g_cy, CARD_W, CARD_H, 10, t->bg);
    zui_draw_round_rect(s, g_cx, g_cy, CARD_W, CARD_H, 10, t->border);
    zui_draw_text_over(s, g_cx + 24, g_cy + 18, "ZeruX OS", t->accent_hi);
    zui_draw_text_over(s, g_cx + 24, g_cy + 40, tr("Choose your account"), t->text_dim);
    for (int i = g_top; i < g_count && i < g_top + ROWS; i++) {
        int32_t x = g_cx + 24, y = g_cy + LIST_Y + (i - g_top) * ROW_H;
        const char *kind = kind_text(g_list[i].rol);
        if (i == g_sel) {
            zui_fill_round_rect(s, x, y, CARD_W - 48, ROW_H - 4, 5, t->raised);
            zui_draw_round_rect(s, x, y, CARD_W - 48, ROW_H - 4, 5, t->accent);
        }
        zui_fill_circle(s, x + 18, y + 11, 5, t->accent_hi);
        zui_fill_round_rect(s, x + 9, y + 18, 18, 8, 4, t->accent_hi);
        zui_draw_text_over(s, x + 40, y + 8, g_list[i].ad, i == g_sel ? t->white : t->text);
        zui_draw_text_over(s, x + CARD_W - 60 - zui_text_width(kind), y + 8, kind, t->text_dim);
    }
    zui_draw_scrollbar(s, g_cx + CARD_W - 16, g_cy + LIST_Y, ROWS * ROW_H, g_count, ROWS, g_top);
    if (g_locked) zui_textbox_draw(s, &g_pass);
    else          zui_draw_text_over(s, g_cx + 24, g_cy + 271, tr("This account has no password."), t->text_dim);
    zui_draw_text_clipped(s, g_cx + 24, g_cy + 346, CARD_W - 48, g_msg, t->warn, 0, t->bg);
    g_btn[B_RESTART].label = g_armed == B_RESTART ? tr("Click again") : tr("Restart");
    g_btn[B_OFF].label = g_armed == B_OFF ? tr("Are you sure?") : tr("Shut down");
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
}

static void show(void) {
    draw(&g_win.surf);
    zui_win_present(&g_win);
}

static void sound(const char *name) {
    const char *av[] = { BIN_DIR "play.elf", name, 0 };
    spawn(av[0], av);
}

/* 1 = girdi */
static int try_login(void) {
    g_locked = hesap_has_password(g_list[g_sel].ad);         /* bu arada terminalden değişmiş olabilir */
    int r = hesap_try(g_list[g_sel].ad, g_locked ? g_pass.text : "");
    if (r == 1) return 1;
    if (!g_locked) { strcpy(g_msg, tr("Locked: system must set its password.")); return 0; }      /* parolasız yönetici ya da system */
    if (r < 0) {
        snprintf(g_msg, sizeof(g_msg), tr("Too many attempts: wait %d s."), -r);
        zui_textbox_set(&g_pass, "");
        return 0;
    }
    printf("[login] %s: wrong password\n", g_list[g_sel].ad);
    strcpy(g_msg, tr("Wrong password."));
    zui_textbox_set(&g_pass, "");
    sound("error");
    sleep(1000);                                             /* deneme yanılmayı yavaşlatır */
    return 0;
}

static void power(int which) {
    if (g_armed != which) { g_armed = which; g_armed_ms = uptime_ms(); return; }
    g_armed = -1;
    if (kctl(which == B_OFF ? "shutdown" : "reboot", 0, 0) < 0) strcpy(g_msg, tr("Cannot shut down."));
}

/* 1 = giriş yapıldı, 0 = yeniden çiz, -1 = olay ilgisiz */
static int on_event(const struct zx_event *ev) {
    int dirty = 0;
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_UP)    { pick(g_sel - 1); return 0; }
        if (ev->a == ZX_KEY_DOWN)  { pick(g_sel + 1); return 0; }
        if (ev->a == ZX_KEY_ENTER) return try_login();
        return g_locked && zui_textbox_event(&g_pass, ev) ? 0 : -1;       /* odak hep parola kutusunda */
    }
    if (ev->type == ZX_EV_MOUSE_WHEEL) { pick(g_sel + (ev->a > 0 ? -1 : 1)); return 0; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && row_at(ev->x, ev->y) >= 0) { pick(row_at(ev->x, ev->y)); return 0; }
    for (int i = 0; i < B_COUNT; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        if (b == 1 && i == B_LOGIN) return try_login();
        if (b == 1) power(i);
        dirty |= b != 0;
    }
    return dirty ? 0 : -1;
}

/* Seçilen hesap g_list[g_sel]. 0 | -1 (ekran açılamadı) */
static int login_screen(void) {
    struct zx_screen_info scr;
    if (zwin_get_screen(&scr) < 0) return -1;
    int32_t sw = (int32_t)scr.width, sh = (int32_t)scr.height;
    layout(sw, sh);
    load();
    struct stat st;
    g_wall = zui_image_create(sw, sh);                       /* önce hedef: resmi çözmek kalan belleğe göre küçülür */
    zui_surface_t *img = g_wall ? zui_image_load(stat("/disk/fat0/images/wallpaper.jpg", &st) == 0 ? "/disk/fat0/images/wallpaper.jpg" : "/disk/fat0/images/wallpaper.png") : 0;
    if (img) zui_image_draw_scaled(g_wall, 0, 0, sw, sh, img);
    else { printf("[login] cannot open wallpaper: %s\n", strerror(errno)); zui_image_destroy(g_wall); g_wall = 0; }
    zui_image_destroy(img);
    if (zui_win_open(&g_win, tr("Sign in"), 0, 0, sw, sh, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_DESKTOP) < 0) return -1;
    show();
    zwin_set_visible(g_win.id, 1);
    zwin_focus(g_win.id);

    int done = 0, status, checked = uptime_ms();
    while (!done) {
        struct zx_event ev;
        int dirty = 0, r = zui_win_poll(&g_win, &ev, 200);
        if (r < 0) break;
        for (; r == 1 && !done; r = zui_win_poll(&g_win, &ev, 0)) {
            int e = on_event(&ev);
            done = e == 1;
            dirty |= e == 0;
        }
        while (wait_nohang(-1, &status) > 0) { }             /* hata sesi */
        if (!done && uptime_ms() - checked >= 2000) {        /* hesaplar telnetten değişebilir */
            static hesap_t now[HESAP_MAX];
            checked = uptime_ms();
            int n = visible(now), same = n == g_count && g_locked == hesap_has_password(g_list[g_sel].ad);
            for (int i = 0; same && i < n; i++) same = now[i].rol == g_list[i].rol && !strcmp(now[i].ad, g_list[i].ad);
            if (!same) { load(); dirty = 1; }
        }
        if (g_armed >= 0 && uptime_ms() - g_armed_ms > ARM_MS) { g_armed = -1; dirty = 1; }
        if (dirty && !done) show();
    }
    zui_textbox_set(&g_pass, "");
    zui_image_destroy(g_wall);
    g_wall = 0;
    zui_win_close(&g_win);
    return done ? 0 : -1;
}

/* ── Oturum ─────────────────────────────────────────────────────────────── */

/* /live/tasks satırı bu kullanıcının işlemi mi: pid | 0 */
static int task_of(const char *line, const char *ad) {
    const char *pid = strstr(line, "PID: "), *user = strstr(line, "  User: "), *end = strchr(line, '\n');
    int n = strlen(ad);
    if (!pid || !user || (end && (pid > end || user > end)) || strncmp(user + 8, ad, n) || (user[8 + n] != '\n' && user[8 + n])) return 0;
    return atoi(pid + 5);
}

/* Oturumdan kalan pencereleri, system dışındaki hesapta bütün programları kapatır (telnet oturumları dahil).
 * system hesabında arka plan işlemleri servislerdir: yalnızca pencere sahipleri kapanır. */
static void close_programs(const char *ad) {
    static struct zx_win_info w[ZX_WIN_MAX];
    static char tasks[ZX_TASKS_TEXT];
    int me = getpid(), n = zwin_list(w, ZX_WIN_MAX);
    for (int i = 0; i < n; i++) if (w[i].owner_pid > 1 && w[i].owner_pid != me) kill_pid(w[i].owner_pid);
    if (!strcmp(ad, HESAP_SYSTEM)) return;
    int fd = open("/live/tasks", O_RDONLY), r;
    n = 0;
    while (fd >= 0 && n < (int)sizeof(tasks) - 1 && (r = read(fd, tasks + n, sizeof(tasks) - 1 - n)) > 0) n += r;
    if (fd >= 0) close(fd);
    tasks[n] = '\0';
    for (const char *p = tasks; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : 0) {
        int pid = task_of(p, ad);
        if (pid > 1 && pid != me) kill_pid(pid);
    }
}

/* Masaüstünü çalıştırır; çökerse programlar açık kalır ve yeniden başlar. 0 = oturum kapandı, -1 = açılamıyor */
static int session(const char *ad) {
    for (int crashes = 0; crashes < 3; ) {
        const char *av[] = { "login", "--session", ad, 0 };
        int st = -1, start = uptime_ms(), pid = spawn(BIN_DIR "login.elf", av);
        for (int r = pid; pid > 0 && (r = wait_pid(-1, &st)) != pid; ) if (r < 0) { st = -1; break; }      /* giriş sesi de toplanır */
        if (st == 0) return 0;
        printf("[login] %s: the desktop ended unexpectedly (%d), restarting\n", ad, st);
        crashes = uptime_ms() - start < CRASH_MS ? crashes + 1 : 1;
        sleep(500);
    }
    return -1;
}

static int run_desktop(const char *ad) {
    const char *av[] = { "desktop", 0 };
    if (hesap_login(ad) == 0) execv(BIN_DIR "desktop.elf", av);
    printf("[login] %s: cannot open session: %s\n", ad, strerror(errno));
    return 1;
}

static int self_test(void) {
    static const char T[] = "[PCB] PID: 7  Name: a.elf  State: READY  User: ali\n[PCB] PID: 8  Name: b.elf  State: READY  User: alinin\n"
                            "[PCB] PID: 1  Name: idle  State: READY\n[PCB] PID: 9  Name: c.elf  State: READY  User: ali";
    const char *l2 = strchr(T, '\n') + 1, *l3 = strchr(l2, '\n') + 1, *l4 = strchr(l3, '\n') + 1;
    app_check(task_of(T, "ali") == 7 && !task_of(l2, "ali") && task_of(l2, "alinin") == 8 && !task_of(l3, "ali") && task_of(l4, "ali") == 9,
              "login: oturumun programlari dogru bulunuyor");

    layout(1024, 768);
    load();
    app_check(g_count >= 1 && (strcmp(g_list[0].ad, HESAP_SYSTEM) == 0) == hesap_direct(HESAP_SYSTEM), "login: hesaplar listeleniyor");
    for (int i = 0; i < HESAP_MAX; i++) { snprintf(g_list[i].ad, ZX_USER_MAX, "sinama-%d", i); g_list[i].rol = ROL_KULLANICI; }
    g_count = HESAP_MAX;
    pick(HESAP_MAX - 1);
    int ok = g_top == HESAP_MAX - ROWS && row_at(g_cx + 40, g_cy + LIST_Y + 5) == g_top && row_at(g_cx + 40, g_cy + LIST_Y + ROWS * ROW_H + 1) < 0;
    pick(0);
    pick(-1);
    app_check(ok && !g_sel && !g_top, "login: uzun hesap listesi kayiyor, tiklama dogru hesaba gider");

    zui_surface_t *s = zui_image_create(1024, 768);
    uint32_t sum[2] = { 0, 0 };
    if (s) for (int k = 0; k < 2; k++) {                     /* parola ekranda harf harf görünmemeli */
        g_locked = 1;
        zui_textbox_set(&g_pass, k ? "bbbb" : "aaaa");
        draw(s);
        for (int32_t i = 0; i < s->w * s->h; i++) sum[k] = sum[k] * 31 + s->pixels[i];
    }
    app_check(s && sum[0] && sum[0] == sum[1], "login: ekran ciziliyor, parola gizli");
    zui_image_destroy(s);
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "test")) return self_test();
    if (argc == 3 && !strcmp(argv[1], "--session")) return run_desktop(argv[2]);

    zui_theme_load_cfg(ZUI_THEME_PATH);
    char first[ZX_USER_MAX];
    int n = hesap_list(g_list, HESAP_MAX), direct = hesap_auto(first) == 0;
    if (direct && !hesap_direct(first)) direct = 0;
    if (!direct && n == 1 && !hesap_has_password(HESAP_SYSTEM)) { strcpy(first, HESAP_SYSTEM); direct = 1; }
    for (;; direct = 0) {
        lang_refresh();                                      /* oturumda değiştirilmiş olabilir */
        if (direct) for (g_sel = 0; strcmp(g_list[g_sel].ad, first); ) g_sel++;
        else if (login_screen() < 0) { printf("[login] cannot open the screen: %s\n", strerror(errno)); return 1; }
        else sound("login");
        char ad[ZX_USER_MAX];
        strcpy(ad, g_list[g_sel].ad);
        g_count = g_sel + 1;
        printf("[login] %s: session opened\n", ad);
        if (session(ad) < 0) strcpy(g_msg, tr("Cannot open the desktop."));
        else { g_msg[0] = '\0'; printf("[login] %s: session closed\n", ad); }
        close_programs(ad);
    }
}
