/* =============================================================================
 * ZeruX OS — VBE (VESA BIOS Extensions) Linear Framebuffer Driver
 * File: kernel/drivers/vbe.c
 *
 * Uses the Bochs/QEMU VBE Dispi Interface (BGA) at I/O ports 0x01CE / 0x01D0.
 * Physical framebuffer address is obtained from the PCI VGA device's BAR0.
 * Then EXPLICITLY mapped into virtual memory page-by-page -- identity mapping
 * only covers ~32 MB and BAR0 is well above that.
 *
 * vbe_refresh_screen() is now dirty-rect aware (kernel/include/dirty_rect.h,
 * part of the Graphics Stage 1 work): instead of always copying the full
 * shadow buffer to VRAM, it flushes only the rects the compositor/gfx2d
 * layer actually marked dirty this frame, PLUS the mouse cursor's old and
 * new footprint (the cursor moves almost every frame and isn't tracked by
 * anything above this file, so it has to mark its own damage here). If
 * dirty_rect.h reports "full screen" (its default until something more
 * specific has been marked -- see dirty_rect.c) or nothing was marked at
 * all besides a stationary cursor, behavior falls back to exactly what it
 * was before: a full-buffer copy, or nothing.
 * =============================================================================
 */

#include "klog.h"
#include "vbe.h"
#include "pci.h"
#include "vmm.h"
#include "pmm.h"
#include "net.h"                         /* kmemset */
#include "serial.h"
#include "boot_info.h"
#include "dirty_rect.h"
#include <stdbool.h>

/* ── Public globals ────────────────────────────────────────────────────────── */
uint16_t  g_vbe_width   = 0;
uint16_t  g_vbe_height  = 0;
uint16_t  g_vbe_bpp     = 0;
uint32_t  g_vbe_pitch   = 0;
uint32_t *g_vbe_buffer  = 0;
int       g_vbe_enabled = 0;


uint32_t *g_vbe_shadow;                /* ekranın RAM'deki kopyası */
#define MAX_W 1920u
#define MAX_H 1200u

/* Monitörün kendi çözünürlüğü ve kartın sundukları: istenen kip açılmadıysa nedeni logdan okunur */
static void log_modes(void) {
    const uint8_t  *e = (const uint8_t *)(uintptr_t)BOOT_EDID_ADDR;
    const uint16_t *m = (const uint16_t *)(uintptr_t)BOOT_MODES_ADDR;
    if (e[1] == 0xFF && (e[54] || e[55])) kinfo("video", "monitor's own resolution: %ux%u", e[56] | (e[58] & 0xF0) << 4, e[59] | (e[61] & 0xF0) << 4);
    else kinfo("video", "the monitor gave no EDID");
    for (uint32_t i = 0; i < m[0] && i < 128; i++) kdbg("video", "  mode %ux%u", m[1 + i * 2], m[2 + i * 2]);
}

/* ── vbe_init() ────────────────────────────────────────────────────────────── */
void vbe_init(uint16_t xres, uint16_t yres, uint16_t bpp) {
    (void)xres; (void)yres; (void)bpp; // Parameters ignored, using Real VESA info


    const boot_info_t *info = boot_info_get();
    
    if (info->vbe_mode == 0) {
        kerr("video", "Bootloader failed to set VESA mode!");
        g_vbe_enabled = 0;
        return;
    }

    g_vbe_width  = info->vbe_width;
    g_vbe_height = info->vbe_height;
    g_vbe_pitch  = info->vbe_pitch;
    g_vbe_bpp    = info->vbe_bpp;
    
    log_modes();
    if (!g_vbe_width || !g_vbe_height || g_vbe_width > MAX_W || g_vbe_height > MAX_H || (g_vbe_bpp != 32 && g_vbe_bpp != 24)) {
        kerr("video", "unsupported mode %dx%dx%d", g_vbe_width, g_vbe_height, g_vbe_bpp);
        return;                      /* g_vbe_enabled 0 kalır: seri konsolla devam */
    }

    uint32_t pages = ((uint32_t)g_vbe_width * g_vbe_height * 4 + 4095) / 4096;
    if (!(g_vbe_shadow = pmm_alloc_blocks(pages))) { kerr("video", "no memory for a %dx%d screen", g_vbe_width, g_vbe_height); return; }
    kmemset(g_vbe_shadow, 0, (size_t)pages * 4096);

    uint32_t phys_base = info->vbe_phys_base;
    uint32_t size_bytes = g_vbe_pitch * g_vbe_height;

    kinfo("video", "VESA %dx%dx%d (pitch %d)", 
                  g_vbe_width, g_vbe_height, g_vbe_bpp, g_vbe_pitch);
    kdbg("video", "LFB Physical Base: 0x%x (Size: %d bytes)", 
                  phys_base, size_bytes);

    /* 3. Map framebuffer into virtual memory (Page by Page) */
    g_vbe_buffer = (uint32_t *)(uintptr_t)phys_base; /* Physical == Virtual for now due to Identity Mapping */
    
    /* Ensure pages are mapped */
    uint32_t num_pages = (size_bytes + 4095) / 4096;
    page_directory_t *kpdir = vmm_get_kernel_page_directory();

    /* Write-combining: yazmalar birleştirilip toplu gönderilir. Gerçek kartta
     * ekrana kopyalama çok hızlanır; PAT yoksa bayrak 0'dır, eskisi gibi çalışır. */
    uint32_t wc = vmm_write_combining_flag();
    kdbg("video", "write-combining: %s", wc ? "on" : "not available");

    for (uint32_t i = 0; i < num_pages; i++) {
        uint32_t page_addr = phys_base + (i * 4096);
        vmm_map_page(kpdir, page_addr, page_addr, 
                     VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | wc);
    }

    kdbg("video", "Framebuffer identity mapped successfully.");
    g_vbe_enabled = 1;
}


/* ── Primitives ────────────────────────────────────────────────────────────── */

void vbe_put_pixel(uint32_t x, uint32_t y, uint32_t color) {
    if (!g_vbe_enabled) return;
    if (x >= g_vbe_width || y >= g_vbe_height) return;
    uint32_t idx = y * g_vbe_width + x;
    g_vbe_shadow[idx] = color;
}

void vbe_fill_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) {
    if (!g_vbe_enabled) return;
    for (uint32_t row = y; row < y + height && row < g_vbe_height; row++) {
        uint32_t idx = row * g_vbe_width + x;
        uint32_t count = (x + width <= g_vbe_width) ? width : (g_vbe_width - x);
        vbe_stosl(&g_vbe_shadow[idx], color, count);
    }
}

/* ── Font rendering (8x16 bitmap) ─────────────────────────────────────────── */
#include "font.h"

static void draw_glyph(uint32_t x, uint32_t y, const uint8_t *glyph, uint32_t fg_color, uint32_t bg_color) {
    for (int row = 0; row < 16; row++) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < 8; col++) {
            uint32_t color = (bits & (0x80 >> col)) ? fg_color : bg_color;
            vbe_put_pixel(x + col, y + row, color);
        }
    }
}

void vbe_draw_string(uint32_t x, uint32_t y, const char *str, uint32_t fg_color, uint32_t bg_color) {
    if (!g_vbe_enabled || !str) return;
    uint32_t cx = x;
    while (*str) {
        if (*str == '\n') {
            cx = x;
            y += 16;
        } else {
            draw_glyph(cx, y, font8x16[font_next(&str)], fg_color, bg_color);
            cx += 8;
            continue;
        }
        str++;
    }
}

void vbe_draw_big(uint32_t x, uint32_t y, const char *str, uint32_t scale, uint32_t color) {
    if (!g_vbe_enabled || !str) return;
    for (; *str; x += 8 * scale) {
        const uint8_t *glyph = font8x16[font_next(&str)];
        for (uint32_t row = 0; row < 16; row++)
            for (uint32_t col = 0; col < 8; col++)
                if (glyph[row] & (0x80 >> col) && x + (col + 1) * scale <= g_vbe_width) vbe_fill_rect(x + col * scale, y + row * scale, scale, scale, color);
    }
}

/* =============================================================================
 * Mouse Cursor UI Support (Save/Restore Background)
 * =============================================================================
 */
#include "mouse.h"

#define CURSOR_W 12
#define CURSOR_H 18

/* Simple arrow shape */
static const char *mouse_shape[CURSOR_H] = {
    "100000000000",
    "121000000000",
    "122100000000",
    "122210000000",
    "122221000000",
    "122222100000",
    "122222210000",
    "122222221000",
    "122222222100",
    "122222222210",
    "122222111111",
    "122122100000",
    "121012210000",
    "110012210000",
    "100001221000",
    "000001221000",
    "000000110000",
    "000000000000"
};

/* Saves the shadow-buffer pixels under the cursor into bg[], then draws
 * the cursor shape onto the shadow buffer in their place. Shared by both
 * the full-copy and dirty-rect paths below so the cursor logic itself
 * only lives in one place. */
static void cursor_paint(int32_t mx, int32_t my, uint32_t *bg) {
    for (int32_t j = 0; j < CURSOR_H; j++) {
        for (int32_t i = 0; i < CURSOR_W; i++) {
            int32_t px = mx + i;
            int32_t py = my + j;
            if (px >= 0 && px < g_vbe_width && py >= 0 && py < g_vbe_height) {
                bg[j * CURSOR_W + i] = g_vbe_shadow[py * g_vbe_width + px];

                char c = mouse_shape[j][i];
                if (c == '1') {
                    g_vbe_shadow[py * g_vbe_width + px] = 0x000000; /* Black */
                } else if (c == '2') {
                    g_vbe_shadow[py * g_vbe_width + px] = 0xFFFFFF; /* White */
                }
            }
        }
    }
}

static void cursor_restore(int32_t mx, int32_t my, const uint32_t *bg) {
    for (int32_t j = 0; j < CURSOR_H; j++) {
        for (int32_t i = 0; i < CURSOR_W; i++) {
            int32_t px = mx + i;
            int32_t py = my + j;
            if (px >= 0 && px < g_vbe_width && py >= 0 && py < g_vbe_height) {
                g_vbe_shadow[py * g_vbe_width + px] = bg[j * CURSOR_W + i];
            }
        }
    }
}

/* Copies shadow[y][x0..x0+w) -> VRAM for a single scanline range, honoring
 * the REAL hardware pitch (g_vbe_pitch, bytes) which may differ from the
 * shadow buffer's tightly-packed pitch (g_vbe_width dwords). */
void vbe_flush_rect(int32_t x, int32_t y, int32_t w, int32_t h) {
    extern void vbe_movsl(void *dst, const void *src, uint32_t dwords);

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int32_t)g_vbe_width)  w = (int32_t)g_vbe_width  - x;
    if (y + h > (int32_t)g_vbe_height) h = (int32_t)g_vbe_height - y;
    if (w <= 0 || h <= 0) return;

    for (int32_t row = 0; row < h; row++) {
        uint32_t sy = (uint32_t)(y + row);
        uint32_t *src = &g_vbe_shadow[sy * g_vbe_width + (uint32_t)x];
        uint8_t  *dst = (uint8_t *)g_vbe_buffer + sy * g_vbe_pitch;
        
        if (g_vbe_bpp == 32) {
            dst += (uint32_t)x * 4u;
            vbe_movsl(dst, src, (uint32_t)w);
        } else if (g_vbe_bpp == 24) {
            dst += (uint32_t)x * 3u;
            for (int32_t col = 0; col < w; col++) {
                uint32_t color = src[col];
                dst[col * 3 + 0] = (uint8_t)(color & 0xFF);
                dst[col * 3 + 1] = (uint8_t)((color >> 8) & 0xFF);
                dst[col * 3 + 2] = (uint8_t)((color >> 16) & 0xFF);
            }
        }
    }
}

static int g_cursor;

void vbe_show_cursor(int on) { g_cursor = on; }

void vbe_refresh_screen(void) {
    if (!g_vbe_enabled) return;

    extern int32_t mouse_x, mouse_y;
    int32_t mx = g_cursor ? mouse_x : -10000;        /* gizliyken ekranın dışında */
    int32_t my = g_cursor ? mouse_y : -10000;

    /* The cursor moves almost every frame and nothing above this file
     * knows to mark it dirty, so it marks its own old + new footprint
     * here before deciding what to flush. */
    static int32_t prev_mx = -10000, prev_my = -10000;
    dirty_mark(prev_mx, prev_my, CURSOR_W, CURSOR_H);
    dirty_mark(mx, my, CURSOR_W, CURSOR_H);
    prev_mx = mx; prev_my = my;

    uint32_t bg[CURSOR_W * CURSOR_H];

    if (dirty_is_full_screen()) {
        /* Full screen refresh honoring hardware pitch */
        cursor_paint(mx, my, bg);
        vbe_flush_rect(0, 0, (int32_t)g_vbe_width, (int32_t)g_vbe_height);
        cursor_restore(mx, my, bg);
        dirty_reset();
        return;
    }

    uint32_t rect_count = dirty_count();
    if (rect_count == 0) {
        /* Nothing changed anywhere -- not even the cursor moved. Do
         * nothing: no cursor redraw, no VRAM writes at all. */
        return;
    }

    cursor_paint(mx, my, bg);
    for (uint32_t i = 0; i < rect_count; i++) {
        dirty_rect_t r;
        if (dirty_get(i, &r)) vbe_flush_rect(r.x, r.y, r.w, r.h);
    }
    cursor_restore(mx, my, bg);

    dirty_reset();
}
