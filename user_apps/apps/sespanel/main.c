/* =============================================================================
 * ZeruX OS — Ses paneli
 * File: user_apps/apps/sespanel/main.c
 * =============================================================================
 * Üst çubuktaki hoparlöre sol tıklanınca simgenin altında açılır; dışına tıklanınca
 * ya da Esc ile kapanır. Genel ses düzeyini değiştirir ve aygıtı gösterir.
 *
 * sespanel        paneli açar. Sol/sağ oklar ve tekerlek düzeyi, M sessizi değiştirir
 * sespanel test   penceresiz denetim (systest çağırır)
 */
#include "apptest.h"
#include "errno.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"
#include "zui.h"

#define TITLE        "Ses"
#define SETTINGS_APP "/disk/fat0/bin/settings.elf"
#define WIDTH    300
#define HEIGHT   196
#define SLIDER_X 56
#define SLIDER_Y 70
#define SLIDER_W 176

enum { B_MUTE, B_SETTINGS, B_COUNT };

static zui_window_t g_win;
static zui_button_t g_btn[B_COUNT];
static sound_info_t g_snd;
static int          g_drag;
static const char  *g_note = "";

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    const sound_info_t *v = &g_snd;
    char line[80];
    zui_clear(s, t->panel);
    zui_draw_rect(s, 0, 0, s->w, s->h, t->accent);
    zui_fill_circle(s, 22, 22, 5, v->ready ? t->ok : t->error);
    zui_draw_text_clipped(s, 36, 14, s->w - 48, sound_state_text(v), t->white, 0, t->panel);
    zui_fill_rect(s, 12, 40, s->w - 24, 1, t->border);

    int on = v->ready && !v->mute;
    zui_draw_speaker(s, 18, SLIDER_Y - 7, sound_waves(v), on ? t->accent_hi : t->text_dim);
    zui_draw_slider(s, SLIDER_X, SLIDER_Y, SLIDER_W, (uint32_t)v->volume, 100, on);
    snprintf(line, sizeof(line), "%d%%", v->volume);
    zui_draw_text_over(s, SLIDER_X + SLIDER_W + 16, SLIDER_Y - 5, line, on ? t->white : t->text_dim);

    if (g_note[0])      snprintf(line, sizeof(line), "%s", g_note);
    else if (v->app[0]) snprintf(line, sizeof(line), "Kullanan: %s", v->app);
    else                snprintf(line, sizeof(line), "%s", v->ready ? "Şu an ses çalan program yok" : "");
    zui_draw_text_clipped(s, 16, 104, s->w - 32, line, g_note[0] ? t->warn : t->text_dim, 0, t->panel);
    g_btn[B_MUTE].label = v->mute ? "Sesi aç" : "Sessiz";
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    zui_win_present(&g_win);
}

/* Düzeyi elle değiştirmek sessizi kaldırır */
static void set_volume(int volume) {
    int r = sound_volume(volume);
    if (r == 0 && g_snd.mute) r = sound_mute(0);
    g_note = r < 0 ? "Ses düzeyi değiştirilemedi" : "";
    sound_info(&g_snd);
}

static void toggle_mute(void) {
    g_note = sound_mute(!g_snd.mute) < 0 ? "Ses düzeyi değiştirilemedi" : "";
    sound_info(&g_snd);
}

/* Yeni düzeyi duyur; aygıtı başka program kullanıyorsa ses.elf sessizce çıkar */
static void click_sound(void) {
    const char *av[] = { "/disk/fat0/bin/ses.elf", "tik", 0 };
    if (g_snd.ready && !g_snd.app[0]) spawn(av[0], av);
}

/* 1 = panel kapanmalı, -1 = yeniden çiz */
static int on_event(const struct zx_event *ev) {
    int step = 0, dirty = 0;
    if (zui_popup_dismissed(&g_win, ev)) return 1;
    if (ev->type == ZX_EV_MOUSE_WHEEL) step = ev->a > 0 ? 5 : -5;
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_RIGHT || ev->a == ZX_KEY_UP)  step = 5;
        if (ev->a == ZX_KEY_LEFT || ev->a == ZX_KEY_DOWN) step = -5;
        if (ev->b == 'm' || ev->b == 'M') { toggle_mute(); return -1; }
    }
    if (step) { set_volume(g_snd.volume + step); return -1; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT &&
        zui_pt_in(ev->x, ev->y, SLIDER_X - 8, SLIDER_Y - 10, SLIDER_W + 16, 26)) g_drag = 1;
    if (g_drag) {
        set_volume((int)zui_slider_at(ev->x, SLIDER_X, SLIDER_W, 100));
        if (ev->type == ZX_EV_MOUSE_UP) { g_drag = 0; click_sound(); }
        return -1;
    }
    for (int i = 0; i < B_COUNT; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        if (b == 1 && i == B_MUTE) toggle_mute();
        if (b == 1 && i == B_SETTINGS) {
            const char *av[] = { SETTINGS_APP, "ses", 0 };
            if (spawn(SETTINGS_APP, av) >= 0) return 1;
            g_note = "Ayarlar açılamadı";
        }
        if (b) dirty = -1;
    }
    return dirty;
}

static int self_test(void) {
    static const char T[] = "{\"state\":\"ready\", \"name\":\"Realtek ALC662\", \"volume\":35, \"mute\":1, \"app\":\"muzik.elf\", "
                            "\"outputs\":\"line-out:1;headphone:0;speaker:?\"}\n";
    sound_info_t v, before;
    app_check(sound_info_parse(T, &v) == 0 && v.ready && !strcmp(v.name, "Realtek ALC662") && v.volume == 35 && v.mute &&
              !strcmp(v.app, "muzik.elf") && v.outputs == 3 && !strcmp(v.out[1].kind, "headphone") && v.out[0].plugged == 1 &&
              v.out[1].plugged == 0 && v.out[2].plugged == -1, "sespanel: durum satiri cozuldu");
    app_check(sound_info_parse("{\"state\":\"none\", \"name\":\"\", \"volume\":100, \"mute\":0, \"app\":\"\", \"outputs\":\"\"}", &v) == 0 &&
              !v.ready && !v.outputs && sound_waves(&v) < 0 && sound_info_parse("", &v) < 0, "sespanel: aygit yok durumu, bos metin reddi");

    int ok = sound_info(&before) == 0 && sound_volume(before.volume == 30 ? 31 : 30) == 0 && sound_mute(1) == 0 && sound_info(&v) == 0;
    ok = ok && v.volume != before.volume && v.mute == 1 && sound_volume(500) == 0 && sound_info(&v) == 0 && v.volume == 100;
    ok = sound_volume(before.volume) == 0 && sound_mute(before.mute) == 0 && ok;
    app_check(ok && sound_info(&v) == 0 && v.volume == before.volume && v.mute == before.mute, "sespanel: ses duzeyi degisti ve geri alindi");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_popup_open(&g_win, TITLE, WIDTH, HEIGHT) < 0) {
        printf("sespanel: pencere acilamadi: %s\n", strerror(errno));
        return 1;
    }
    zui_button_init(&g_btn[B_MUTE], B_MUTE, 16, HEIGHT - 44, 124, 30, "", 0);
    zui_button_init(&g_btn[B_SETTINGS], B_SETTINGS, WIDTH - 140, HEIGHT - 44, 124, 30, "Ses ayarları", 1);
    sound_info(&g_snd);
    draw();

    int last = uptime_ms(), quit = 0, st;
    while (!quit) {
        struct zx_event ev;
        int dirty = 0, r = zui_win_poll(&g_win, &ev, 50);
        if (r < 0) break;
        for (; r == 1 && !quit; r = zui_win_poll(&g_win, &ev, 0)) {
            int e = on_event(&ev);
            quit = e == 1;
            dirty |= e;
        }
        while (wait_nohang(-1, &st) > 0) { }
        if (!g_drag && zui_popup_dismissed(&g_win, 0)) quit = 1;
        if (uptime_ms() - last >= 1000) { last = uptime_ms(); sound_info(&g_snd); dirty = 1; }
        if (dirty && !quit) draw();
    }
    zui_win_close(&g_win);
    return 0;
}
