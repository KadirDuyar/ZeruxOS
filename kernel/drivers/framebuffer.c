/* =============================================================================
 * ZeruX OS — Framebuffer Manager (Graphics Subsystem, Stage 1)
 * File: kernel/drivers/framebuffer.c
 * =============================================================================
 */

#include "klog.h"
#include "framebuffer.h"
#include "dirty_rect.h"
#include "vbe.h"
#include "serial.h"
#include <stddef.h>

static gfx_surface_t g_screen_surface;
static bool          g_ready = false;

void fb_init(void) {
    if (!g_vbe_enabled) {
        kerr("video", "vbe_init() must succeed before fb_init() runs.");
        g_ready = false;
        return;
    }

    /* The screen surface is just a view over the existing VBE shadow
     * buffer — no extra copy, no extra allocation. */
    surface_wrap(&g_screen_surface, g_vbe_shadow, g_vbe_width, g_vbe_height, g_vbe_width);

    dirty_init(g_vbe_width, g_vbe_height);

    g_ready = true;
    kdbg("video", "Framebuffer Manager ready: %ux%ux%u (back-buffer = VBE shadow)",
                  g_vbe_width, g_vbe_height, g_vbe_bpp);
}

bool fb_is_ready(void) {
    return g_ready;
}

fb_info_t fb_get_info(void) {
    fb_info_t info;
    info.width  = g_vbe_width;
    info.height = g_vbe_height;
    info.bpp    = g_vbe_bpp;
    info.pitch  = g_vbe_pitch;
    return info;
}

gfx_surface_t *fb_get_screen_surface(void) {
    return g_ready ? &g_screen_surface : NULL;
}

void fb_present(void) {
    if (!g_ready) return;

    if (dirty_is_full_screen()) {
        vbe_flush_rect(0, 0, (int32_t)g_vbe_width, (int32_t)g_vbe_height);
    } else {
        uint32_t n = dirty_count();
        for (uint32_t i = 0; i < n; i++) {
            dirty_rect_t r;
            if (dirty_get(i, &r)) {
                vbe_flush_rect(r.x, r.y, r.w, r.h);
            }
        }
    }
    dirty_reset();
}
