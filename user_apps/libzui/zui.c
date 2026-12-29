/* =============================================================================
 * ZeruX OS — libzui 2D Çizim ve Pencere Sarmalayıcı
 * File: user_apps/libzui/zui.c
 * =============================================================================
 */
#include "zui.h"
#include "string.h"

void zui_surface_wrap(zui_surface_t *s, uint32_t *pixels, int32_t w, int32_t h, int32_t pitch) {
    if (!s) return;
    s->pixels = pixels;
    s->w = w;
    s->h = h;
    s->pitch = pitch;
    s->owns_pixels = 0;
    s->file_w = s->file_h = 0;
    zui_reset_clip(s);
}

void zui_reset_clip(zui_surface_t *s) {
    if (!s) return;
    s->clip_x = 0;
    s->clip_y = 0;
    s->clip_w = s->w;
    s->clip_h = s->h;
}

void zui_set_clip(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!s) return;
    if (w <= 0 || h <= 0) { s->clip_w = s->clip_h = 0; return; }     /* boş alan: hiçbir şey çizilmez */
    int32_t x0 = x > 0 ? x : 0;
    int32_t y0 = y > 0 ? y : 0;
    int32_t x1 = (x <= s->w - w) ? x + w : s->w;
    int32_t y1 = (y <= s->h - h) ? y + h : s->h;
    if (x0 < s->clip_x) x0 = s->clip_x;
    if (y0 < s->clip_y) y0 = s->clip_y;
    if (x1 > s->clip_x + s->clip_w) x1 = s->clip_x + s->clip_w;
    if (y1 > s->clip_y + s->clip_h) y1 = s->clip_y + s->clip_h;
    s->clip_x = x0;
    s->clip_y = y0;
    s->clip_w = (x1 > x0) ? (x1 - x0) : 0;
    s->clip_h = (y1 > y0) ? (y1 - y0) : 0;
}

void zui_clear(zui_surface_t *s, uint32_t color) {
    if (!s || !s->pixels) return;
    uint32_t c = color & 0x00FFFFFFu;
    for (int32_t y = 0; y < s->h; y++) {
        uint32_t *row = s->pixels + y * s->pitch;
        for (int32_t x = 0; x < s->w; x++) row[x] = c;
    }
}

void zui_put_pixel(zui_surface_t *s, int32_t x, int32_t y, uint32_t color) {
    if (!s || !s->pixels) return;
    if (x < s->clip_x || y < s->clip_y || x >= s->clip_x + s->clip_w || y >= s->clip_y + s->clip_h) return;
    s->pixels[y * s->pitch + x] = color & 0x00FFFFFFu;
}

void zui_fill_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (!s || !s->pixels || w <= 0 || h <= 0) return;
    int32_t x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    if (x0 < s->clip_x) x0 = s->clip_x;
    if (y0 < s->clip_y) y0 = s->clip_y;
    if (x1 > s->clip_x + s->clip_w) x1 = s->clip_x + s->clip_w;
    if (y1 > s->clip_y + s->clip_h) y1 = s->clip_y + s->clip_h;
    if (x1 <= x0 || y1 <= y0) return;
    uint32_t c = color & 0x00FFFFFFu;
    for (int32_t row = y0; row < y1; row++) {
        uint32_t *p = s->pixels + row * s->pitch + x0;
        for (int32_t col = x0; col < x1; col++) *p++ = c;
    }
}

void zui_draw_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    zui_fill_rect(s, x, y, w, 1, color);
    zui_fill_rect(s, x, y + h - 1, w, 1, color);
    zui_fill_rect(s, x, y, 1, h, color);
    zui_fill_rect(s, x + w - 1, y, 1, h, color);
}

void zui_draw_line(zui_surface_t *s, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
    int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int32_t dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int32_t sx = x0 < x1 ? 1 : -1;
    int32_t sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        zui_put_pixel(s, x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void fill_quad(zui_surface_t *s, int32_t cx, int32_t cy, int32_t r, uint32_t col, int32_t sx, int32_t sy) {
    int32_t x = r;
    for (int32_t y = 0; y <= r; y++) {
        while (x > 0 && x * x + y * y > r * r) x--;
        for (int32_t px = 0; px <= x; px++) zui_put_pixel(s, cx + sx * px, cy + sy * y, col);
    }
}

static void draw_quad(zui_surface_t *s, int32_t cx, int32_t cy, int32_t r, uint32_t col, int32_t sx, int32_t sy) {
    int32_t x = r;
    for (int32_t y = 0; y <= r; y++) {
        while (x > 0 && x * x + y * y > r * r) x--;
        zui_put_pixel(s, cx + sx * x, cy + sy * y, col);
    }
}

void zui_fill_round_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
    if (!s || w <= 0 || h <= 0) return;
    int32_t maxr = (w < h ? w : h) / 2;
    if (r > maxr) r = maxr;
    if (r <= 0) { zui_fill_rect(s, x, y, w, h, color); return; }
    zui_fill_rect(s, x + r, y, w - 2 * r, h, color);
    zui_fill_rect(s, x, y + r, r, h - 2 * r, color);
    zui_fill_rect(s, x + w - r, y + r, r, h - 2 * r, color);
    fill_quad(s, x + r, y + r, r, color, -1, -1);
    fill_quad(s, x + w - r - 1, y + r, r, color, 1, -1);
    fill_quad(s, x + r, y + h - r - 1, r, color, -1, 1);
    fill_quad(s, x + w - r - 1, y + h - r - 1, r, color, 1, 1);
}

void zui_draw_round_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
    if (!s || w <= 0 || h <= 0) return;
    int32_t maxr = (w < h ? w : h) / 2;
    if (r > maxr) r = maxr;
    if (r <= 0) { zui_draw_rect(s, x, y, w, h, color); return; }
    zui_fill_rect(s, x + r, y, w - 2 * r, 1, color);
    zui_fill_rect(s, x + r, y + h - 1, w - 2 * r, 1, color);
    zui_fill_rect(s, x, y + r, 1, h - 2 * r, color);
    zui_fill_rect(s, x + w - 1, y + r, 1, h - 2 * r, color);
    draw_quad(s, x + r, y + r, r, color, -1, -1);
    draw_quad(s, x + w - r - 1, y + r, r, color, 1, -1);
    draw_quad(s, x + r, y + h - r - 1, r, color, -1, 1);
    draw_quad(s, x + w - r - 1, y + h - r - 1, r, color, 1, 1);
}

void zui_draw_circle(zui_surface_t *s, int32_t cx, int32_t cy, int32_t r, uint32_t color) {
    if (!s || r <= 0) return;
    int32_t x = r, y = 0, err = 0;
    while (x >= y) {
        zui_put_pixel(s, cx + x, cy + y, color); zui_put_pixel(s, cx + y, cy + x, color);
        zui_put_pixel(s, cx - y, cy + x, color); zui_put_pixel(s, cx - x, cy + y, color);
        zui_put_pixel(s, cx - x, cy - y, color); zui_put_pixel(s, cx - y, cy - x, color);
        zui_put_pixel(s, cx + y, cy - x, color); zui_put_pixel(s, cx + x, cy - y, color);
        y++;
        if (err <= 0) err += 2 * y + 1;
        if (err > 0) { x--; err -= 2 * x + 1; }
    }
}

void zui_fill_circle(zui_surface_t *s, int32_t cx, int32_t cy, int32_t r, uint32_t color) {
    if (!s || r <= 0) return;
    int32_t x = r;
    for (int32_t y = 0; y <= r; y++) {
        while (x > 0 && x * x + y * y > r * r) x--;
        zui_fill_rect(s, cx - x, cy + y, 2 * x + 1, 1, color);
        zui_fill_rect(s, cx - x, cy - y, 2 * x + 1, 1, color);
    }
}

void zui_gradient_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                       uint32_t c0, uint32_t c1, int vertical) {
    if (!s || w <= 0 || h <= 0) return;
    int32_t r0 = (int32_t)((c0 >> 16) & 0xFF), g0 = (int32_t)((c0 >> 8) & 0xFF), b0 = (int32_t)(c0 & 0xFF);
    int32_t r1 = (int32_t)((c1 >> 16) & 0xFF), g1 = (int32_t)((c1 >> 8) & 0xFF), b1 = (int32_t)(c1 & 0xFF);
    if (vertical) {
        int32_t steps = h > 1 ? h - 1 : 1;
        for (int32_t row = 0; row < h; row++) {
            uint32_t r = (uint32_t)(r0 + (r1 - r0) * row / steps);
            uint32_t g = (uint32_t)(g0 + (g1 - g0) * row / steps);
            uint32_t b = (uint32_t)(b0 + (b1 - b0) * row / steps);
            zui_fill_rect(s, x, y + row, w, 1, (r << 16) | (g << 8) | b);
        }
    } else {
        int32_t steps = w > 1 ? w - 1 : 1;
        for (int32_t col = 0; col < w; col++) {
            uint32_t r = (uint32_t)(r0 + (r1 - r0) * col / steps);
            uint32_t g = (uint32_t)(g0 + (g1 - g0) * col / steps);
            uint32_t b = (uint32_t)(b0 + (b1 - b0) * col / steps);
            zui_fill_rect(s, x + col, y, 1, h, (r << 16) | (g << 8) | b);
        }
    }
}

void zui_blit(zui_surface_t *dst, int32_t dx, int32_t dy,
              const zui_surface_t *src, int32_t sx, int32_t sy, int32_t w, int32_t h) {
    if (!dst || !src || !dst->pixels || !src->pixels || w <= 0 || h <= 0) return;
    if (sx < 0) { w += sx; dx -= sx; sx = 0; }
    if (sy < 0) { h += sy; dy -= sy; sy = 0; }
    if (sx + w > src->w) w = src->w - sx;
    if (sy + h > src->h) h = src->h - sy;
    if (dx < dst->clip_x) { int32_t d = dst->clip_x - dx; w -= d; sx += d; dx = dst->clip_x; }
    if (dy < dst->clip_y) { int32_t d = dst->clip_y - dy; h -= d; sy += d; dy = dst->clip_y; }
    if (dx + w > dst->clip_x + dst->clip_w) w = dst->clip_x + dst->clip_w - dx;
    if (dy + h > dst->clip_y + dst->clip_h) h = dst->clip_y + dst->clip_h - dy;
    if (w <= 0 || h <= 0) return;
    for (int32_t r = 0; r < h; r++) {
        const uint32_t *sr = src->pixels + (sy + r) * src->pitch + sx;
        uint32_t *dr = dst->pixels + (dy + r) * dst->pitch + dx;
        for (int32_t c = 0; c < w; c++) {
            uint32_t px = sr[c];
            uint32_t a = px >> 24;
            if (a == 0) continue;
            if (a == 255) {
                dr[c] = px & 0x00FFFFFFu;
            } else {
                uint32_t dp = dr[c];
                uint32_t ia = 255u - a;
                uint32_t rr = (((px >> 16) & 0xFF) * a + ((dp >> 16) & 0xFF) * ia) / 255u;
                uint32_t rg = (((px >> 8) & 0xFF) * a + ((dp >> 8) & 0xFF) * ia) / 255u;
                uint32_t rb = ((px & 0xFF) * a + (dp & 0xFF) * ia) / 255u;
                dr[c] = (rr << 16) | (rg << 8) | rb;
            }
        }
    }
}

void zui_stretch_blit(zui_surface_t *dst, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                      const zui_surface_t *src, int32_t sx, int32_t sy, int32_t sw, int32_t sh) {
    if (!dst || !src || !dst->pixels || !src->pixels || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    if (dw == sw && dh == sh) { zui_blit(dst, dx, dy, src, sx, sy, sw, sh); return; }
    int32_t xr = (sw << 16) / dw;
    int32_t yr = (sh << 16) / dh;
    int32_t c0 = dst->clip_x > dx ? dst->clip_x - dx : 0;             /* yalnızca görünen sütunlar */
    int32_t c1 = dst->clip_x + dst->clip_w - dx < dw ? dst->clip_x + dst->clip_w - dx : dw;
    int32_t last = -1;                                                /* az önce çizilen kaynak satırı; saydam pikseli yoksa kopyalanabilir */
    for (int32_t row = 0; row < dh; row++) {
        int32_t py = dy + row, solid = 1;
        if (py < dst->clip_y || py >= dst->clip_y + dst->clip_h) continue;
        int32_t srcy = sy + ((row * yr) >> 16);
        if (srcy < 0 || srcy >= src->h) continue;
        if (srcy == last && c1 > c0) {
            uint32_t *to = dst->pixels + py * dst->pitch + dx + c0;
            memcpy(to, to - dst->pitch, (c1 - c0) * 4);
            continue;
        }
        const uint32_t *sr = src->pixels + srcy * src->pitch;
        uint32_t *dr = dst->pixels + py * dst->pitch;
        for (int32_t col = c0; col < c1; col++) {
            int32_t px = dx + col;
            int32_t srcx = sx + ((col * xr) >> 16);
            if (srcx < 0 || srcx >= src->w) continue;
            uint32_t sc = sr[srcx];
            uint32_t a = sc >> 24;
            if (a != 255) solid = 0;
            if (a == 0) continue;
            if (a == 255) {
                dr[px] = sc & 0x00FFFFFFu;
            } else {
                uint32_t dp = dr[px];
                uint32_t ia = 255u - a;
                uint32_t rr = (((sc >> 16) & 0xFF) * a + ((dp >> 16) & 0xFF) * ia) / 255u;
                uint32_t rg = (((sc >> 8) & 0xFF) * a + ((dp >> 8) & 0xFF) * ia) / 255u;
                uint32_t rb = ((sc & 0xFF) * a + (dp & 0xFF) * ia) / 255u;
                dr[px] = (rr << 16) | (rg << 8) | rb;
            }
        }
        last = solid ? srcy : -1;
    }
}

/* ── Pencere yardımcıları ───────────────────────────────────────────────── */
int zui_win_open(zui_window_t *w, const char *title, int32_t x, int32_t y,
                 int32_t cw, int32_t ch, uint32_t flags, uint32_t layer) {
    if (!w) return -1;
    memset(w, 0, sizeof(*w));
    w->id = zwin_open(title, x, y, cw, ch, flags, layer);
    if (w->id < 0) return -1;
    if (zui_win_remap(w) < 0) {
        zwin_destroy(w->id);
        w->id = -1;
        return -1;
    }
    return 0;
}

void zui_win_close(zui_window_t *w) {
    if (!w || w->id < 0) return;
    zwin_destroy(w->id);
    w->id = -1;
    w->surf.pixels = 0;
}

int zui_win_remap(zui_window_t *w) {
    if (!w || w->id < 0) return -1;
    if (zwin_map(w->id, &w->map) < 0) return -1;
    zui_surface_wrap(&w->surf, (uint32_t *)w->map.pixels,
                     (int32_t)w->map.width, (int32_t)w->map.height, (int32_t)w->map.pitch);
    return 0;
}

void zui_win_present(zui_window_t *w) {
    if (!w || w->id < 0) return;
    zwin_damage(w->id, 0);
}

void zui_win_present_rect(zui_window_t *w, int32_t x, int32_t y, int32_t rw, int32_t rh) {
    if (!w || w->id < 0) return;
    zwin_damage_rect(w->id, x, y, rw, rh);
}

int zui_win_poll(zui_window_t *w, struct zx_event *ev, int32_t timeout_ms) {
    if (!w || w->id < 0 || !ev) return -1;
    int r = zwin_event(w->id, ev, timeout_ms);
    if (r == 1) {
        if (ev->type == ZX_EV_MOUSE_MOVE || ev->type == ZX_EV_MOUSE_DOWN ||
            ev->type == ZX_EV_MOUSE_UP || ev->type == ZX_EV_MOUSE_WHEEL) {
            w->mouse_x = ev->x;
            w->mouse_y = ev->y;
            w->mouse_btn = (uint32_t)ev->b;
        }
    }
    return r;
}

int zui_popup_open(zui_window_t *w, const char *title, int32_t cw, int32_t ch) {
    struct zx_screen_info scr;
    if (zwin_get_screen(&scr) < 0) return -1;
    return zui_win_open(w, title, (int32_t)scr.width - cw - 8, (int32_t)scr.taskbar_h + 6, cw, ch,
                        ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_RESIZE, ZX_WIN_LAYER_NORMAL);
}

/* Masaüstüne tıklamak odağı değiştirmez; bu yüzden fareye de bakılır. Üst çubuk hariç:
 * simgeye ikinci tıkta paneli masaüstü kapatır, burada da kapansaydı yeniden açılırdı. */
int zui_popup_dismissed(const zui_window_t *w, const struct zx_event *ev) {
    struct zx_screen_info scr;
    struct zx_mouse_state m;
    if (ev) return ev->type == ZX_EV_CLOSE || (ev->type == ZX_EV_FOCUS && !ev->a) || (ev->type == ZX_EV_KEY_DOWN && ev->a == ZX_KEY_ESC);
    return zwin_get_mouse(&m) == 0 && m.buttons && zwin_get_screen(&scr) == 0 && m.y >= (int32_t)scr.taskbar_h &&
           !zui_pt_in(m.x, m.y, (int32_t)scr.width - w->surf.w - 8, (int32_t)scr.taskbar_h + 6, w->surf.w, w->surf.h);
}
