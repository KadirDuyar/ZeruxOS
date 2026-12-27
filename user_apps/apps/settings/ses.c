/* =============================================================================
 * ZeruX OS — Ayarlar: Ses
 * File: user_apps/apps/settings/ses.c
 * =============================================================================
 */
#include "settings.h"
#include "stdio.h"
#include "string.h"
#include "sysinfo.h"

#define SLIDER_X (PAGE_X + 34)
#define SLIDER_Y 106
#define SLIDER_W 230

enum { B_MUTE, B_TEST, B_COUNT };

static zui_button_t g_btn[B_COUNT];
static sound_info_t g_snd;
static int          g_drag;
static const char  *g_note = "";

static void init(void) {
    zui_button_init(&g_btn[B_MUTE], B_MUTE, PAGE_X + PAGE_W - 110, SLIDER_Y - 12, 110, 30, "", 0);
    zui_button_init(&g_btn[B_TEST], B_TEST, PAGE_X, 312, 150, 30, "Sesi sına", 1);
}

static void refresh(void) { sound_info(&g_snd); }

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    const sound_info_t *v = &g_snd;
    int on = v->ready && !v->mute;
    char line[48];
    status(s, v->ready ? t->ok : t->error, v->ready ? "Ses aygıtı hazır" : sound_state_text(v));

    zui_draw_speaker(s, PAGE_X, SLIDER_Y - 7, sound_waves(v), on ? t->accent_hi : t->text_dim);
    zui_draw_slider(s, SLIDER_X, SLIDER_Y, SLIDER_W, (uint32_t)v->volume, 100, on);
    snprintf(line, sizeof(line), "%d%%", v->volume);
    zui_draw_text_over(s, SLIDER_X + SLIDER_W + 16, SLIDER_Y - 5, line, on ? t->white : t->text_dim);

    int32_t y = 148;
    y = row(s, y, "Ses kartı", v->ready ? v->name : "-");
    y = row(s, y, "Kullanan program", v->app[0] ? v->app : "yok");
    for (int i = 0; i < v->outputs; i++)
        y = row(s, y, sound_output_text(v->out[i].kind),
                v->out[i].plugged < 0 ? "takılı mı bilinmiyor" : v->out[i].plugged ? "takılı" : "takılı değil");

    g_btn[B_MUTE].label = v->mute ? "Sesi aç" : "Sessiz";
    if (v->ready) g_btn[B_TEST].state &= ~ZUI_STATE_DISABLED;
    else          g_btn[B_TEST].state |= ZUI_STATE_DISABLED;
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    note(s, g_note[0] ? g_note : v->ready ? "" : !strcmp(v->state, "off") ? "Açmak için cfg/boot.cfg içindeki sound=0 satırını silin." :
         "BIOS'ta tümleşik ses (Onboard Audio) açık mı? Ayrıntı: dmesg", t->warn);
}

static void set_volume(int volume) {                         /* düzeyi elle değiştirmek sessizi kaldırır */
    int r = sound_volume(volume);
    if (r == 0 && g_snd.mute) r = sound_mute(0);
    g_note = r < 0 ? "Ses düzeyi değiştirilemedi." : "";
    refresh();
}

static void toggle_mute(void) {
    g_note = sound_mute(!g_snd.mute) < 0 ? "Ses düzeyi değiştirilemedi." : "";
    refresh();
}

static void tested(int status) { g_note = status ? "Ses çalınamadı." : ""; }

static void test_sound(void) {
    refresh();
    g_note = g_snd.app[0] ? "Aygıtı başka program kullanıyor; önce onu durdurun." : g_snd.mute || !g_snd.volume ? "Ses kapalı: önce sesi açın." :
             run_child("ses.elf", "bildirim", tested) < 0 ? "Sınama başlatılamadı." : "Sınama sesi çalınıyor...";
}

static int event(const struct zx_event *ev) {
    int dirty = 0;
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_LEFT)  { set_volume(g_snd.volume - 5); return 1; }
        if (ev->a == ZX_KEY_RIGHT) { set_volume(g_snd.volume + 5); return 1; }
        if (ev->b == 'm' || ev->b == 'M') { toggle_mute(); return 1; }
    }
    if (ev->type == ZX_EV_MOUSE_WHEEL && ev->x >= PAGE_X) { set_volume(g_snd.volume + (ev->a > 0 ? 5 : -5)); return 1; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT &&
        zui_pt_in(ev->x, ev->y, SLIDER_X - 8, SLIDER_Y - 10, SLIDER_W + 16, 26)) g_drag = 1;
    if (g_drag) {
        set_volume((int)zui_slider_at(ev->x, SLIDER_X, SLIDER_W, 100));
        if (ev->type == ZX_EV_MOUSE_UP) g_drag = 0;
        return 1;
    }
    for (int i = 0; i < B_COUNT; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        if (b == 1) { if (i == B_MUTE) toggle_mute(); else test_sound(); }
        dirty |= b != 0;
    }
    return dirty;
}

const page_t PAGE_SOUND = { "ses", "Ses", init, refresh, draw, event };
