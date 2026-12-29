/* =============================================================================
 * ZeruX OS — Masaüstü: üst çubuk
 * File: user_apps/apps/desktop/bar.c
 * =============================================================================
 * [logo ZeruX OS] [çan] | [açık pencereler ...]     kullanıcı, ağ, ses | saat/tarih | yeniden başlat | kapat
 * Çizim ve tıklama aynı yerleşim hesabını kullanır.
 */
#include "shell.h"
#include "kctl.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"

#define BTN_Y    4
#define BTN_H    28
#define BELL_X   120
#define WIN_X0   164
#define WIN_MAX  168                     /* bir pencere düğmesinin en büyük genişliği */
#define CLOCK_W  96
#define NET_W    40
#define USR_W    34
#define SND_W    36
#define ARM_MS   3000                    /* kapatma ikinci tıkı bu süre içinde bekler */
#define LEAVE_MS 30000                   /* açık programlar bu sürede kapanmazsa kapatmadan vazgeçilir */

static zui_window_t   g_bar;
static zui_surface_t *g_logo, *g_net, *g_rst, *g_off;
static int            g_hover = HIT_NONE, g_armed = HIT_NONE, g_armed_ms, g_up;
static int            g_leave = HIT_NONE, g_leave_ms;      /* kapatılıyor: açık programların kapanması bekleniyor */
static sound_info_t   g_snd, g_saved;    /* g_saved: cfg/sound.cfg'deki düzey */
static uint16_t       g_time[7];         /* yıl, ay, gün, saat, dakika, saniye, ms */

static int32_t off_x(int32_t sw)   { return sw - 36; }
static int32_t rst_x(int32_t sw)   { return sw - 70; }
static int32_t clock_x(int32_t sw) { return rst_x(sw) - 6 - CLOCK_W; }
static int32_t snd_x(int32_t sw)   { return clock_x(sw) - SND_W; }
static int32_t net_x(int32_t sw)   { return snd_x(sw) - NET_W; }
static int32_t usr_x(int32_t sw)   { return net_x(sw) - USR_W; }

/* Az pencerede geniş, çok pencerede hepsi sığacak kadar dar */
int32_t bar_button(int32_t sw, int i, int n, int32_t *w) {
    int32_t each = n ? (usr_x(sw) - 8 - WIN_X0) / n : WIN_MAX;
    if (each > WIN_MAX) each = WIN_MAX;
    *w = each - 4;
    return WIN_X0 + i * each;
}

int bar_hit(int32_t sw, int n, int32_t x, int32_t y) {
    if (y < 0 || y >= BAR_H || x < 0) return HIT_NONE;
    if (x >= off_x(sw)) return HIT_SHUTDOWN;
    if (x >= rst_x(sw)) return HIT_RESTART;
    if (x >= snd_x(sw) && x < clock_x(sw)) return HIT_SOUND;
    if (x >= net_x(sw) && x < snd_x(sw)) return HIT_NET;
    if (x >= usr_x(sw) && x < net_x(sw)) return HIT_USER;
    if (x < BELL_X) return HIT_LOGO;
    if (x < BELL_X + BELL_W) return HIT_BELL;
    for (int i = 0; i < n; i++) {
        int32_t w, bx = bar_button(sw, i, n, &w);
        if (x >= bx && x < bx + w) return i;
    }
    return HIT_NONE;
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void draw_window(zui_surface_t *s, const win_t *win, int32_t x, int32_t w, int hover) {
    const zui_theme_t *t = zui_theme_get();
    int small = win->state == ZX_WIN_STATE_MINIMIZED;
    zui_fill_round_rect(s, x, BTN_Y, w, BTN_H, 4, win->focused ? t->raised : small ? t->bg_deep : t->panel);
    if (hover) zui_draw_round_rect(s, x, BTN_Y, w, BTN_H, 4, t->accent);
    if (win->focused) zui_fill_rect(s, x + 6, BAR_H - 5, w - 12, 2, t->accent_hi);
    else if (!small)  zui_fill_rect(s, x + w / 2 - 6, BAR_H - 5, 12, 2, t->border);

    int32_t tx = x + 6;
    zui_surface_t *icon = win->app >= 0 ? dock_small(win->app) : 0;
    if (icon) {
        zui_image_draw(s, w < 32 ? x + (w - 20) / 2 : tx, BTN_Y + 3, icon);
        tx += 26;
    }
    char text[ZX_WIN_TITLE_MAX + 4];
    int fit = (x + w - 6 - tx) / 8;
    if (fit < 1) return;
    strcpy(text, win->title);
    if (fit < zui_utf8_count(text, strlen(text))) strcpy((char *)zui_utf8_skip(text, fit > 4 ? fit - 2 : fit), fit > 4 ? ".." : "");
    zui_draw_text_over(s, tx, BTN_Y + 5, text, win->focused ? t->white : small ? t->text_dim : t->text);
}

static void draw_power(zui_surface_t *s, int32_t x, zui_surface_t *icon, const char *letter, int code) {
    const zui_theme_t *t = zui_theme_get();
    if (g_armed == code || g_leave == code) zui_fill_round_rect(s, x, BTN_Y, 30, BTN_H, 4, t->close);
    else if (g_hover == code) zui_fill_round_rect(s, x, BTN_Y, 30, BTN_H, 4, t->raised);
    if (icon) zui_image_draw(s, x + 5, BTN_Y + 4, icon);
    else      zui_draw_text_over(s, x + 11, BTN_Y + 6, letter, t->error);
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_bar.surf;
    int32_t sw = s->w;
    int n = wins_count();
    char line[32];
    zui_clear(s, t->bg_deep);
    zui_fill_rect(s, 0, BAR_H - 1, sw, 1, t->border);

    if (g_hover == HIT_LOGO) zui_fill_round_rect(s, 4, 3, BELL_X - 8, 30, 4, t->panel);
    if (g_logo) zui_image_draw(s, 8, 4, g_logo);
    zui_draw_text_over(s, 44, 10, "ZeruX OS", t->accent_hi);
    notify_bell(s, BELL_X, BTN_Y, g_hover == HIT_BELL);
    zui_fill_rect(s, WIN_X0 - 7, 8, 1, 20, t->border);
    for (int i = 0; i < n; i++) {
        int32_t w, x = bar_button(sw, i, n, &w);
        draw_window(s, wins_at(i), x, w, g_hover == i);
    }

    int32_t ux = usr_x(sw);
    if (g_hover == HIT_USER) zui_fill_round_rect(s, ux, BTN_Y, USR_W, BTN_H, 4, t->raised);
    zui_fill_circle(s, ux + USR_W / 2, 13, 5, t->accent_hi);                /* baş ve omuzlar */
    zui_fill_round_rect(s, ux + USR_W / 2 - 9, 21, 18, 8, 4, t->accent_hi);

    /* Ağ simgesi: bağlantı yokken üstü çizili */
    int32_t nx = net_x(sw), gx = nx + (NET_W - 20) / 2;
    if (g_hover == HIT_NET) zui_fill_round_rect(s, nx + 4, BTN_Y, NET_W - 8, BTN_H, 4, t->raised);
    if (g_net) zui_image_draw(s, gx, 8, g_net);
    else       zui_draw_text_over(s, gx + 2, 10, tr("Network"), t->accent_hi);
    if (!g_up) {
        blend_rect(s, gx, 8, 20, 20, t->bg_deep, 150);
        for (int32_t i = 0; i < 2; i++) zui_draw_line(s, gx + 1 + i, 26, gx + 17 + i, 9, t->error);
    }
    int32_t vx = snd_x(sw);
    if (g_hover == HIT_SOUND) zui_fill_round_rect(s, vx, BTN_Y, SND_W - 4, BTN_H, 4, t->raised);
    zui_draw_speaker(s, vx + 6, 8, sound_waves(&g_snd), sound_waves(&g_snd) < 0 ? t->text_dim : t->accent_hi);
    if (g_armed != HIT_NONE || g_leave != HIT_NONE) {
        const char *ask = g_leave != HIT_NONE ? tr("Waiting for open programs. Click again to close anyway") : g_armed == HIT_SHUTDOWN ? tr("Shut down: click again") : tr("Restart: click again");
        int32_t w = zui_text_width(ask) + 12;
        zui_fill_rect(s, ux - w, 2, w, 32, t->bg_deep);
        zui_draw_text_over(s, ux - w + 6, 10, ask, t->warn);
    }

    int32_t cx = clock_x(sw);
    zui_fill_rect(s, cx, 8, 1, 20, t->border);
    snprintf(line, sizeof(line), "%02u:%02u:%02u", g_time[3], g_time[4], g_time[5]);
    zui_draw_text_over(s, cx + (CLOCK_W - 64) / 2, 2, line, t->white);
    snprintf(line, sizeof(line), "%02u.%02u.%u", g_time[2], g_time[1], g_time[0]);
    zui_draw_text_over(s, cx + (CLOCK_W - 80) / 2, 18, line, t->text_dim);
    zui_fill_rect(s, cx + CLOCK_W, 8, 1, 20, t->border);
    draw_power(s, rst_x(sw), g_rst, "R", HIT_RESTART);
    draw_power(s, off_x(sw), g_off, "K", HIT_SHUTDOWN);
    zui_win_present(&g_bar);
}

/* ── Olaylar ────────────────────────────────────────────────────────────── */

/* Simgelerin panelleri. Sol tık açar, ikincisi kapatır; sağ tık Ayarlar'ın o bölümünü açar */
static struct { int hit, pid; const char *panel, *page; } g_tray[] = {
    { HIT_NET,   0, BIN_DIR "netpanel.elf",  "network" },
    { HIT_SOUND, 0, BIN_DIR "soundpanel.elf", "sound" },
};
#define TRAY ((int)(sizeof(g_tray) / sizeof(g_tray[0])))

static void tray_click(int hit, int settings) {
    int was = 0;
    for (int i = 0; i < TRAY; i++) {                         /* aynı yerde açılırlar: öteki de kapanır */
        if (g_tray[i].pid <= 0) continue;
        kill_pid(g_tray[i].pid);
        was |= g_tray[i].hit == hit;
    }
    for (int i = 0; i < TRAY; i++) {
        if (g_tray[i].hit != hit || (was && !settings)) continue;
        if (settings) { bar_settings(g_tray[i].page); continue; }
        const char *av[] = { g_tray[i].panel, 0 };
        int pid = spawn(av[0], av);
        if (pid < 0) shell_error(tr("Cannot open panel"));
        else g_tray[i].pid = pid;
    }
}

void bar_reaped(int pid, int status) {
    for (int i = 0; i < TRAY; i++) {
        if (pid != g_tray[i].pid) continue;
        g_tray[i].pid = 0;
        if (status == ZUI_POPUP_SETTINGS) bar_settings(g_tray[i].page);
    }
}

void bar_settings(const char *page) {
    const char *av[] = { BIN_DIR "settings.elf", page, 0 };
    if (spawn(av[0], av) < 0) shell_error(tr("Cannot open Settings"));
}

void bar_save_sound(void) {
    if (g_snd.volume == g_saved.volume && g_snd.mute == g_saved.mute) return;
    sound_save(&g_snd);
    g_saved = g_snd;
}

/* Görünen pencere varsa hepsini küçült, yoksa hepsini geri getir */
static void toggle_show_desktop(void) {
    int any = 0;
    for (int i = 0; i < wins_count(); i++) any |= wins_at(i)->state != ZX_WIN_STATE_MINIMIZED;
    for (int i = 0; i < wins_count(); i++) zwin_minimize(wins_at(i)->id, any);
}

#define GOODBYE_MS 3000                  /* kapanış sesi 2,1 sn; takılırsa kapanmayı engellemesin */

/* Kapanış sesini bitene kadar bekler (ses aygıtı yoksa program hemen biter) */
static void goodbye(void) {
    sound_info(&g_snd);
    bar_save_sound();
    int pid = shell_sound("shutdown"), st;
    for (int t = 0; pid > 0 && t < GOODBYE_MS && wait_nohang(pid, &st) == 0; t += 50) sleep(50);
}

static void finish(int hit) {
    g_leave = HIT_NONE;
    kctl(hit == HIT_SHUTDOWN ? "shutdown screen" : "reboot screen", 0, 0);         /* yazı hemen, ses onun ardından */
    goodbye();
    if (kctl(hit == HIT_SHUTDOWN ? "shutdown" : "reboot", 0, 0) < 0) shell_error(tr("Cannot shut down"));
}

/* Programlara kapanma isteği gider: kaydedilmemiş belgesi olan sorar, ötekiler hemen kapanır */
static void leave(int hit) {
    wins_refresh();
    if (!wins_count()) { finish(hit); return; }
    for (int i = 0; i < wins_count(); i++) zwin_ask_close(wins_at(i)->id);
    g_leave = hit;
    g_leave_ms = uptime_ms();
}

static int leave_tick(int now) {
    static int asked;
    if (g_leave == HIT_NONE) { asked = 0; return 0; }
    if (!wins_count()) { finish(g_leave); return 1; }
    if (now - g_leave_ms > LEAVE_MS) { g_leave = HIT_NONE; return 1; }
    if (asked || now - g_leave_ms < 500) return 0;
    asked = 1;                                               /* soruyu öne getir */
    zwin_minimize(wins_at(0)->id, 0);
    zwin_focus(wins_at(0)->id);
    return 1;
}

static void click(int32_t x, int32_t y) {
    int hit = bar_hit(g_bar.surf.w, wins_count(), x, y);
    if (hit == HIT_SHUTDOWN || hit == HIT_RESTART) {
        if (g_leave == hit) { finish(hit); return; }
        /* Yanlışlıkla kapanmasın: ilk tık onay ister, ikincisi yapar */
        if (g_armed != hit) { g_armed = hit; g_armed_ms = uptime_ms(); return; }
        g_armed = HIT_NONE;
        leave(hit);
        return;
    }
    g_armed = g_leave = HIT_NONE;                            /* çubukta başka yere tık: vazgeçildi */
    if (hit == HIT_NET || hit == HIT_SOUND) tray_click(hit, 0);
    if (hit == HIT_USER) shell_user_menu(usr_x(g_bar.surf.w), BAR_H);
    if (hit == HIT_BELL) notify_toggle();
    if (hit == HIT_LOGO) toggle_show_desktop();
    if (hit >= 0 && hit < wins_count()) wins_click(hit);
}

int bar_open(int32_t sw) {
    if (zui_win_open(&g_bar, "Top bar", 0, 0, sw, BAR_H, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS | ZX_WIN_FLAG_HIDDEN,
                     ZX_WIN_LAYER_TASKBAR) < 0) return -1;
    zui_surface_t *net = zui_png_load("/disk/fat0/images/network.png");
    g_net = zui_image_shrink(net, 20);
    zui_image_destroy(net);
    g_logo = zui_png_load("/disk/fat0/images/logo.png");
    g_rst = zui_png_load("/disk/fat0/images/restart.png");
    g_off = zui_png_load("/disk/fat0/images/shutdown.png");
    sound_info(&g_snd);
    g_saved = g_snd;
    notify_open();
    bar_tick(1);
    return zwin_set_visible(g_bar.id, 1);
}

void bar_tick(int dirty) {
    struct zx_event ev;
    struct zx_mouse_state m;
    static int net_ms = -10000;
    int now = uptime_ms();
    while (zui_win_poll(&g_bar, &ev, 0) == 1) {
        int hit = bar_hit(g_bar.surf.w, 0, ev.x, ev.y);
        if (ev.type == ZX_EV_MOUSE_WHEEL && hit == HIT_SOUND && sound_volume(g_snd.volume + (ev.a > 0 ? 5 : -5)) == 0) {
            sound_info(&g_snd);
            dirty = 1;
        }
        if (ev.type != ZX_EV_MOUSE_DOWN) continue;
        if (ev.a == ZX_BTN_LEFT) { click(ev.x, ev.y); dirty = 1; }
        else if (ev.a == ZX_BTN_RIGHT && (hit == HIT_NET || hit == HIT_SOUND)) tray_click(hit, 1);
    }
    /* Fare çubuktan çıkınca olay gelmez: vurguyu konumdan hesapla */
    int hover = zwin_get_mouse(&m) == 0 ? bar_hit(g_bar.surf.w, wins_count(), m.x, m.y) : HIT_NONE;
    if (hover != g_hover) { g_hover = hover; dirty = 1; }
    if (g_armed != HIT_NONE && now - g_armed_ms > ARM_MS) { g_armed = HIT_NONE; dirty = 1; }
    dirty |= leave_tick(now) | notify_tick();
    if (now - net_ms >= 1000) {
        net_info_t net;
        sound_info_t was = g_snd;
        net_ms = now;
        net_info(&net);
        if (net.up != g_up) { g_up = net.up; dirty = 1; }
        sound_info(&g_snd);
        if (sound_waves(&g_snd) != sound_waves(&was)) dirty = 1;
        if (g_snd.volume == was.volume && g_snd.mute == was.mute) bar_save_sound();       /* bir saniyedir oynanmıyor */
    }
    uint16_t t[7];
    if (syscall2(ZX_SYS_TIME, 1, (intptr_t)t) == 0 && t[5] != g_time[5]) { memcpy(g_time, t, sizeof(t)); dirty = 1; }
    if (dirty) draw();
}
