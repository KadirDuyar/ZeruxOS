/* =============================================================================
 * ZeruX OS — Masaüstü: duvar kağıdı, saydam yüzeyler, dosya simgeleri
 * File: user_apps/apps/desktop/paint.c
 * =============================================================================
 */
#include "shell.h"
#include "string.h"

static zui_surface_t *g_wall;

int wall_load(const char *path, int32_t w, int32_t h) {
    /* Hedef önce ayrılır: resmi çözmek için kullanılan bellek heap'in sonunda kalıp geri verilebilsin */
    g_wall = zui_image_create(w, h);
    if (!g_wall) return -1;
    const zui_theme_t *t = zui_theme_get();
    zui_gradient_rect(g_wall, 0, 0, w, h, t->bg_deep, t->bg, 1);
    zui_surface_t *img = zui_image_load(path);
    if (img) zui_image_draw_scaled(g_wall, 0, 0, w, h, img);
    zui_image_destroy(img);
    return 0;
}

void wall_copy(zui_surface_t *dst, int32_t dx, int32_t dy, int32_t sx, int32_t sy, int32_t w, int32_t h) {
    if (dx < 0) { w += dx; sx -= dx; dx = 0; }
    if (dy < 0) { h += dy; sy -= dy; dy = 0; }
    if (dx + w > dst->w) w = dst->w - dx;
    if (dy + h > dst->h) h = dst->h - dy;
    if (sx < 0 || sy < 0 || w <= 0 || sx + w > g_wall->w) return;
    for (int32_t y = 0; y < h && sy + y < g_wall->h; y++)
        memcpy(dst->pixels + (dy + y) * dst->pitch + dx, g_wall->pixels + (sy + y) * g_wall->pitch + sx, (uint32_t)w * 4u);
}

uint32_t mix(uint32_t a, uint32_t b, uint32_t alpha) {
    uint32_t na = 255u - alpha, rb, g;
    rb = (((a & 0xFF00FFu) * na + (b & 0xFF00FFu) * alpha) >> 8) & 0xFF00FFu;
    g  = (((a & 0x00FF00u) * na + (b & 0x00FF00u) * alpha) >> 8) & 0x00FF00u;
    return rb | g;
}

void blend_rect(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color, uint32_t alpha) {
    int32_t x1 = x + w, y1 = y + h;
    if (x < s->clip_x) x = s->clip_x;
    if (y < s->clip_y) y = s->clip_y;
    if (x1 > s->clip_x + s->clip_w) x1 = s->clip_x + s->clip_w;
    if (y1 > s->clip_y + s->clip_h) y1 = s->clip_y + s->clip_h;
    for (; y < y1; y++) {
        uint32_t *p = s->pixels + y * s->pitch;
        for (int32_t c = x; c < x1; c++) p[c] = mix(p[c], color, alpha);
    }
}

void glass(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color, uint32_t alpha) {
    for (int32_t row = 0; row < h; row++) {
        int32_t in = 0, edge = row < r ? r - 1 - row : row >= h - r ? row - (h - r) : -1;
        if (edge >= 0) { in = r; while (in > 0 && (r - in) * (r - in) + edge * edge < r * r) in--; }
        blend_rect(s, x + in, y + row, w - 2 * in, 1, color, alpha);
    }
}

/* ── Dosya simgeleri ────────────────────────────────────────────────────── */

static void page(zui_surface_t *s, int32_t x, int32_t y, uint32_t paper, uint32_t edge) {
    zui_fill_round_rect(s, x + 8, y + 2, 32, 44, 3, paper);
    zui_draw_round_rect(s, x + 8, y + 2, 32, 44, 3, edge);
}

void art_draw(zui_surface_t *s, int32_t x, int32_t y, const icon_t *k) {
    const zui_theme_t *t = zui_theme_get();
    if (k->is_disk) {
        zui_fill_round_rect(s, x + 3, y + 10, 42, 28, 5, t->raised);
        zui_draw_round_rect(s, x + 3, y + 10, 42, 28, 5, t->accent);
        zui_fill_rect(s, x + 9, y + 27, 30, 1, t->border);
        zui_fill_circle(s, x + 37, y + 32, 2, t->ok);
        zui_draw_text_over(s, x + 8, y + 11, "ZX", t->accent_hi);
    } else if (k->is_dir) {
        zui_fill_round_rect(s, x + 3, y + 7, 20, 12, 3, mix(t->accent, t->bg_deep, 90));
        zui_fill_round_rect(s, x + 3, y + 12, 42, 30, 4, t->accent);
        zui_fill_rect(s, x + 6, y + 15, 36, 1, t->accent_hi);
    } else if (path_has_ext(k->name, "elf")) {
        zui_fill_round_rect(s, x + 4, y + 6, 40, 36, 5, t->bg_deep);
        zui_draw_round_rect(s, x + 4, y + 6, 40, 36, 5, t->ok);
        zui_draw_text_over(s, x + 10, y + 15, ">_", t->ok);
    } else if (files_is_audio(k->name)) {
        page(s, x, y, t->text, t->border);
        zui_fill_circle(s, x + 18, y + 31, 4, t->accent);         /* nota */
        zui_fill_circle(s, x + 30, y + 28, 4, t->accent);
        zui_fill_rect(s, x + 20, y + 13, 3, 18, t->accent);
        zui_fill_rect(s, x + 32, y + 10, 3, 18, t->accent);
        for (int32_t i = 0; i < 15; i++) zui_fill_rect(s, x + 20 + i, y + 13 - i / 5, 1, 4, t->accent);
    } else if (files_is_video(k->name)) {
        zui_fill_round_rect(s, x + 3, y + 8, 42, 32, 3, t->text);
        zui_fill_rect(s, x + 10, y + 11, 28, 26, t->bg_deep);     /* film şeridi */
        for (int32_t i = 0; i < 4; i++) { zui_fill_rect(s, x + 5, y + 12 + 7 * i, 3, 3, t->bg_deep); zui_fill_rect(s, x + 40, y + 12 + 7 * i, 3, 3, t->bg_deep); }
        for (int32_t i = 0; i < 8; i++) zui_fill_rect(s, x + 20 + i, y + 16 + i, 1, 16 - 2 * i, t->accent_hi);
    } else if (files_is_image(k->name)) {
        zui_fill_round_rect(s, x + 3, y + 7, 42, 34, 3, t->text);
        zui_fill_rect(s, x + 6, y + 10, 36, 28, mix(t->accent, t->bg_deep, 120));
        zui_fill_circle(s, x + 33, y + 17, 3, t->warn);
        for (int32_t i = 0; i < 12; i++) zui_fill_rect(s, x + 18 - i, y + 26 + i, 2 * i + 1, 1, t->ok);
        for (int32_t i = 0; i < 8; i++)  zui_fill_rect(s, x + 32 - i, y + 30 + i, 2 * i + 1, 1, mix(t->ok, t->bg_deep, 90));
    } else {
        int web = path_has_ext(k->name, "html") || path_has_ext(k->name, "htm");
        page(s, x, y, t->text, t->border);
        for (int32_t i = 0; i < 5; i++) zui_fill_rect(s, x + 13, y + 10 + i * 6, i == 4 ? 12 : 22, 2, t->border);
        if (web) {
            zui_fill_round_rect(s, x + 4, y + 26, 40, 16, 4, t->accent);
            zui_draw_text_over(s, x + 8, y + 26, "HTML", t->bg_deep);
        }
    }
}

void art_ghost(zui_surface_t *s, int32_t x, int32_t y, const icon_t *k) {
    static uint32_t back[IC_ART * IC_ART];
    for (int32_t r = 0; r < IC_ART; r++)
        for (int32_t c = 0; c < IC_ART; c++)
            if (zui_pt_in(x + c, y + r, 0, 0, s->w, s->h)) back[r * IC_ART + c] = s->pixels[(y + r) * s->pitch + x + c];
    art_draw(s, x, y, k);
    for (int32_t r = 0; r < IC_ART; r++) {
        for (int32_t c = 0; c < IC_ART; c++) {
            if (!zui_pt_in(x + c, y + r, s->clip_x, s->clip_y, s->clip_w, s->clip_h)) continue;
            uint32_t *p = &s->pixels[(y + r) * s->pitch + x + c];
            *p = mix(*p, back[r * IC_ART + c], 100);
        }
    }
}
