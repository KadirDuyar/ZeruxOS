/* =============================================================================
 * ZeruX OS — Açılış ekranı (logo + kare kare dolan çubuk)
 * File: kernel/gui/splash.c
 * =============================================================================
 * Çubuk, logonun ekranda kalma süresini gösterir; açılışa ek süre katmaz.
 * Bu sırada ağ (DHCP) arka planda çalışmaya devam eder.
 */

#include "splash.h"
#include "framebuffer.h"
#include "dirty_rect.h"
#include "gfx2d.h"
#include "png.h"
#include "theme.h"
#include "timer.h"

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

    gfx_surface_t *logo = png_load("/disk/fat0/boot.png");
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
