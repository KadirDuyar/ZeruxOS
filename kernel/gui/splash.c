/* =============================================================================
 * ZeruX OS — Açılış ekranı (logo + kare kare dolan çubuk), kapanış ekranı
 * File: kernel/gui/splash.c
 * =============================================================================
 * Çubuk, logonun ekranda kalma süresini gösterir; açılışa ek süre katmaz.
 * Bu sırada ağ (DHCP) arka planda çalışmaya devam eder.
 */

#include "splash.h"
#include "compositor.h"
#include "disk.h"
#include "framebuffer.h"
#include "dirty_rect.h"
#include "gfx2d.h"
#include "keyboard.h"
#include "klog.h"
#include "panic.h"
#include "png.h"
#include "theme.h"
#include "task.h"
#include "timer.h"
#include "vbe.h"

/* c0'dan c1'e n adımlık geçişin i. rengi (logodaki camgöbeği → mavi) */
static uint32_t blend(uint32_t c0, uint32_t c1, uint32_t i, uint32_t n) {
    uint32_t out = 0;
    for (int sh = 16; sh >= 0; sh -= 8) {
        int32_t a = (int32_t)((c0 >> sh) & 0xFF), b = (int32_t)((c1 >> sh) & 0xFF);
        out |= (uint32_t)(a + (b - a) * (int32_t)i / (int32_t)n) << sh;
    }
    return out;
}

void splash_draw_bar(gfx_surface_t *s, int32_t x, int32_t y, uint32_t filled) {
    for (uint32_t i = 0; i < SPLASH_CELLS; i++) {
        int32_t cx = x + (int32_t)i * (SPLASH_CELL + SPLASH_GAP);
        if (i < filled) {
            gfx_fill_rect(s, cx, y, SPLASH_CELL, SPLASH_CELL,
                          blend(THEME_ACCENT_HI, THEME_TITLE_BOT, i, SPLASH_CELLS - 1));
        } else {
            gfx_fill_rect(s, cx, y, SPLASH_CELL, SPLASH_CELL, THEME_BG_DEEP);
            gfx_draw_rect(s, cx, y, SPLASH_CELL, SPLASH_CELL, THEME_BORDER);
        }
    }
}

void splash_run(void) {
    gfx_surface_t *screen = fb_get_screen_surface();
    if (!screen) return;

    gfx_surface_t *logo = png_load("/disk/fat0/images/boot.png");
    if (logo) {
        gfx_stretch_blit(screen, 0, 0, (int32_t)screen->width, (int32_t)screen->height,
                         logo, 0, 0, (int32_t)logo->width, (int32_t)logo->height);
        surface_destroy(logo);
        dirty_mark_all();
    }

    int32_t x = ((int32_t)screen->width - SPLASH_BAR_W) / 2;
    int32_t y = (int32_t)screen->height * 7 / 8;             /* logodaki yazının altı */
    for (uint32_t n = 0; n <= SPLASH_CELLS; n++) {
        splash_draw_bar(screen, x, y, n);
        fb_present();
        timer_sleep_ms(SPLASH_STEP_MS);
    }
}

/* ── Kapanış ekranı ─────────────────────────────────────────────────────── */

static volatile int      g_bye;                  /* 0 = yok, 1 = kapatma, 2 = yeniden başlatma */
static volatile int      g_bye_drawn;
static volatile uint32_t g_bye_ms, g_bye_start;

static void draw_centered(uint32_t y, const char *s, uint32_t scale, uint32_t color) {
    uint32_t n = 0;
    for (const char *p = s; *p; p++) n += (*p & 0xC0) != 0x80;               /* UTF-8: devam baytları harf değildir */
    vbe_draw_big((g_vbe_width - n * 8 * scale) / 2, y, s, scale, color);
}

static void goodbye_draw(void) {
    static const char *const TEXT[2][3] = {
        { "Shutting down...", "Restarting...", "Saving your files. Please do not turn off the power." },
        { "Kapatılıyor...", "Yeniden başlatılıyor...", "Dosyalar kaydediliyor. Lütfen elektriği kesmeyin." },
    };
    const char *const *text = TEXT[panic_language(NULL)[0] == 't'];
    vbe_fill_rect(0, 0, g_vbe_width, g_vbe_height, THEME_BLACK);
    draw_centered(g_vbe_height / 2 - 48, text[g_bye - 1], 3, 0xFFFFFF);
    draw_centered(g_vbe_height / 2 + 24, text[2], 1, 0xC8D2DC);
    vbe_flush_rect(0, 0, (int32_t)g_vbe_width, (int32_t)g_vbe_height);
    g_bye_drawn = 1;
}

/* ── Sistem diski yok ekranı ────────────────────────────────────────────── */

#define LOST_WAIT_MS 2000                /* port sıfırlaması gibi kısa kopmalar ekrana çıkmaz */
#define LOST_TOP     150
#define LOST_LOG     8192

static enum { LOST_NO, LOST_WAIT, LOST_SHOWN, LOST_CLOSED } g_lost;
static uint32_t g_lost_at;

/* Günlüğün sonundan ekrana sığan kadar satır; uzun satır kesilir */
static void draw_log_tail(uint32_t top) {
    static char text[LOST_LOG + 1];
    uint32_t len = klog_dump(text, LOST_LOG), rows = (g_vbe_height - top - 16) / 16, cols = (g_vbe_width - 32) / 8;
    while (len && text[len - 1] == '\n') len--;
    text[len] = '\0';
    uint32_t at = len;
    for (uint32_t n = 0; at; at--) if (text[at - 1] == '\n' && ++n == rows) break;
    for (uint32_t y = top; at < len; y += 16) {
        uint32_t end = at, n = 0;
        while (end < len && text[end] != '\n') end++;
        uint32_t cut = at;
        while (cut < end && n < cols) { do cut++; while (cut < end && (text[cut] & 0xC0) == 0x80); n++; }
        text[cut] = '\0';
        vbe_draw_string(16, y, text + at, 0xC8D2DC, THEME_BLACK);
        at = end + 1;
    }
}

static void lost_draw(void) {
    static const char *const TEXT[2][3] = {
        { "The system disk does not answer",
          "Unplug the USB stick and plug it back in; ZeruX goes on by itself. Esc: back to the desktop.",
          "If it does not come back, take a photo of these last log lines:" },
        { "Sistem diski yanıt vermiyor",
          "USB belleği çıkarıp yeniden takın; ZeruX kendiliğinden sürer. Esc: masaüstüne dön.",
          "Geri gelmezse bu son günlük satırlarının fotoğrafını çekin:" },
    };
    const char *const *text = TEXT[panic_language(NULL)[0] == 't'];
    vbe_fill_rect(0, 0, g_vbe_width, g_vbe_height, THEME_BLACK);
    draw_centered(24, text[0], 2, 0xFFFFFF);
    draw_centered(76, text[1], 1, 0xFFFFFF);
    draw_centered(108, text[2], 1, 0xC8D2DC);
    draw_log_tail(LOST_TOP);
    vbe_flush_rect(0, 0, (int32_t)g_vbe_width, (int32_t)g_vbe_height);
}

static int lost_frame(void) {
    kbd_event_t key;
    if (!disk_system_lost()) {
        if (g_lost == LOST_SHOWN) compositor_repaint_all();
        g_lost = LOST_NO;
    } else if (g_lost == LOST_NO) {
        g_lost_at = timer_get_uptime_ms();
        g_lost = LOST_WAIT;
    } else if (g_lost == LOST_WAIT && timer_get_uptime_ms() - g_lost_at >= LOST_WAIT_MS) {
        lost_draw();
        g_lost = LOST_SHOWN;
    }
    while (g_lost == LOST_SHOWN && keyboard_get_event(&key)) {
        if (!key.pressed || key.code != ZX_KEY_ESC) continue;
        g_lost = LOST_CLOSED;
        compositor_repaint_all();
    }
    return g_lost == LOST_SHOWN;
}

int splash_frame(void) {
    if (!g_bye) return lost_frame();
    if (g_bye_ms && timer_get_uptime_ms() - g_bye_start >= g_bye_ms) { splash_goodbye_end(); return 0; }
    if (!g_bye_drawn) goodbye_draw();
    return 1;
}

void splash_goodbye(int restart, uint32_t ms) {
    if (!g_vbe_enabled) return;
    int want = restart ? 2 : 1;
    g_bye_start = timer_get_uptime_ms();
    g_bye_ms    = ms;
    if (g_bye != want) { g_bye_drawn = 0; g_bye = want; }
    /* Yarım kalmış bir masaüstü karesi üstüne binmesin diye masaüstü thread'i çizer; o çalışmıyorsa biz */
    for (int i = 0; i < 50 && !g_bye_drawn; i++) task_sleep_ms(10);
    if (!g_bye_drawn) goodbye_draw();
}

void splash_goodbye_end(void) {
    if (!g_bye) return;
    compositor_repaint_all();
    g_bye = 0;
}
