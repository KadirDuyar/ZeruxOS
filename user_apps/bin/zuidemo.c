/* =============================================================================
 * ZeruX OS — libzui Örnek ve Test Programı (Adım 2)
 * File: user_apps/bin/zuidemo.c
 * =============================================================================
 * Kullanım:
 *   zuidemo          -> bütün denetimleri gösteren etkileşimli pencere
 *   zuidemo test     -> otomatik kütüphane testleri ([PASS]/[FAIL] zui: ...)
 */
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "zui.h"

static int run_tests(void) {
    int pass = 0, fail = 0;
#define CHK(cond, msg) do { if (cond) { pass++; printf("[PASS] zui: %s\n", msg); } else { fail++; printf("[FAIL] zui: %s\n", msg); } } while (0)

    const zui_theme_t *t = zui_theme_get();
    CHK(t && t->accent == 0x35B4E6u && t->bg == 0x0B1A2Bu, "varsayilan tema renkleri");

    /* Türkçe UTF-8 genişliği: 6 harf = 48 piksel */
    CHK(zui_text_width("çğıöşü") == 48 && zui_text_width("ÇĞIÖŞÜ") == 48, "Turkce UTF-8 karakter genisligi");

    /* Metin kutusu: Türkçe harf, imleç, ortaya ekleme, silme */
    static const struct { int32_t a, b; } KEYS[] = {
        { 'a', 'a' }, { 0, 0x15F }, { 'c', 'c' }, { ZX_KEY_LEFT, 0 }, { ZX_KEY_LEFT, 0 }, { 'x', 'x' },    /* ax|şc */
        { ZX_KEY_DELETE, 0 }, { ZX_KEY_END, 0 }, { 0, 0x131 }, { ZX_KEY_HOME, 0 }, { 0, 0x130 },           /* İ|axcı */
        { ZX_KEY_RIGHT, 0 }, { ZX_KEY_BACKSPACE, 0 },                                                      /* İ|xcı */
    };
    zui_textbox_t tb;
    zui_textbox_init(&tb, 0, 0, 100, 30, "");
    tb.state = ZUI_STATE_FOCUSED;
    for (unsigned i = 0; i < sizeof(KEYS) / sizeof(KEYS[0]); i++) {
        struct zx_event ev = { ZX_EV_KEY_DOWN, 0, 0, 0, KEYS[i].a, KEYS[i].b, 0 };
        zui_textbox_event(&tb, &ev);
    }
    CHK(!strcmp(tb.text, "İxcı") && tb.len == 6 && tb.cur == 2, "metin kutusu: Turkce harf, ok tuslari, Home/End/Delete");

    /* Bozuk PNG / BMP yalnızca NULL döndürür, çökmez */
    static const uint8_t bad_png[] = { 0x89,'P','N','G',13,10,26,10, 0,0,0,13,'I','H','D','R', 0x7F,0,0,0, 0,0,0,4, 8,6,0,0,0 };
    static const uint8_t bad_bmp[] = { 'B','M', 10,0,0,0, 0,0,0,0, 54,0,0,0 };
    CHK(zui_png_load_mem(bad_png, sizeof(bad_png)) == 0, "bozuk PNG guvenle reddedilir");
    CHK(zui_bmp_load_mem(bad_bmp, sizeof(bad_bmp)) == 0, "bozuk BMP guvenle reddedilir");

    /* Geçerli 2x1 24bpp BMP */
    static const uint8_t good_bmp[62] = {
        'B','M', 62,0,0,0, 0,0,0,0, 54,0,0,0, 40,0,0,0, 2,0,0,0, 1,0,0,0, 1,0, 24,0,
        [54] = 0xFF,0,0, 0,0,0xFF
    };
    zui_surface_t *bm = zui_bmp_load_mem(good_bmp, sizeof(good_bmp));
    CHK(bm && bm->w == 2 && bm->h == 1 && bm->pixels[0] == 0xFF0000FFu && bm->pixels[1] == 0xFFFF0000u,
        "gecerli 24bpp BMP dogru aciliyor");
    zui_image_destroy(bm);

    /* Eksik ve bozuk theme.cfg varsayılanları bozmaz */
    CHK(zui_theme_load_cfg("/disk/fat0/cfg/yoktema.cfg") < 0 && zui_theme_get()->accent == 0x35B4E6u,
        "eksik theme.cfg varsayilanlari korur");

    /* Çizim kırpma denetimi */
    zui_surface_t *cv = zui_image_create(16, 16);
    CHK(cv != 0, "cizim yuzeyi ayrildi");
    if (cv) {
        zui_set_clip(cv, 4, 4, 4, 4);
        zui_fill_rect(cv, 0, 0, 16, 16, 0x00FFFFFFu);
        int cnt = 0;
        for (int i = 0; i < 256; i++) if (cv->pixels[i]) cnt++;
        CHK(cnt == 16, "kirpma alani disina cizilmez");
        zui_image_destroy(cv);
    }

    printf("=== SONUC: %d/%d zui testi basarili ===\n", pass, pass + fail);
#undef CHK
    return fail;
}

static void draw_demo(zui_window_t *win, zui_button_t *btns, zui_textbox_t *tb,
                      zui_menu_t *menu, const char *status, zui_surface_t *logo) {
    const zui_theme_t *t = zui_theme_get();
    zui_clear(&win->surf, t->bg);
    zui_draw_panel(&win->surf, 16, 16, win->surf.w - 32, win->surf.h - 32, 1);

    if (logo) zui_image_draw(&win->surf, 28, 28, logo);
    zui_draw_text_over(&win->surf, logo ? 64 : 28, 32, "ZeruX libzui Örnek — ÇĞIÖŞÜ çğıöşü", t->accent_hi);
    zui_draw_text_over(&win->surf, 28, 60, status, t->text_dim);

    for (int i = 0; i < 4; i++) zui_button_draw(&win->surf, &btns[i]);
    zui_textbox_draw(&win->surf, tb);
    zui_draw_scrollbar(&win->surf, win->surf.w - 32, 92, 140, 100, 30, 20);
    zui_menu_draw(&win->surf, menu);
    zui_win_present(win);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return run_tests();

    zui_window_t win;
    if (zui_win_open(&win, "libzui Demo", 180, 120, 480, 280, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("Pencere acilamadi\n");
        return 1;
    }

    zui_button_t btns[4];
    zui_button_init(&btns[0], 1, 28, 96, 100, 30, "Tamam", 1);
    zui_button_init(&btns[1], 2, 140, 96, 100, 30, "Menü", 0);
    zui_button_init(&btns[2], 3, 252, 96, 100, 30, "Odaklı", 0);
    btns[2].state |= ZUI_STATE_FOCUSED;
    zui_button_init(&btns[3], 4, 364, 96, 84, 30, "Pasif", 0);
    btns[3].state |= ZUI_STATE_DISABLED;

    zui_textbox_t tb;
    zui_textbox_init(&tb, 28, 148, 360, 32, "Metin girin...");
    zui_textbox_set(&tb, "Güvenli masaüstü hazır!");

    zui_menu_t menu;
    zui_menu_init(&menu);
    zui_menu_add(&menu, 10, "Yenile", 0);
    zui_menu_add(&menu, 11, "Ayarlar", 0);
    zui_menu_add_sep(&menu);
    zui_menu_add(&menu, 12, "Pasif Seçenek", 1);
    zui_menu_add(&menu, 13, "Kapat", 0);

    zui_surface_t *logo = zui_png_load("/disk/fat0/images/logo.png");
    const char *status = "Sağ tıklayarak veya Menü düğmesiyle menüyü açın.";
    draw_demo(&win, btns, &tb, &menu, status, logo);

    struct zx_event ev;
    int running = 1;
    while (running) {
        int r = zui_win_poll(&win, &ev, 100);
        if (r <= 0) continue;
        int dirty = 0;

        if (ev.type == ZX_EV_CLOSE) break;
        if (ev.type == ZX_EV_RESIZE) { if (zui_win_remap(&win) == 0) dirty = 1; }

        if (menu.open) {
            int mr = zui_menu_event(&menu, &ev);
            if (mr == 13) running = 0;
            else if (mr > 0) { status = "Menüden seçim yapıldı."; dirty = 1; }
            else if (mr != 0) dirty = 1;
        } else {
            if (ev.type == ZX_EV_MOUSE_DOWN && ev.a == ZX_BTN_RIGHT) {
                zui_menu_show(&menu, ev.x, ev.y, win.surf.w, win.surf.h);
                dirty = 1;
            }
            for (int i = 0; i < 4; i++) {
                int br = zui_button_event(&btns[i], &ev);
                if (br == 1) {
                    if (btns[i].id == 1) status = "Tamam düğmesine tıklandı!";
                    else if (btns[i].id == 2) zui_menu_show(&menu, btns[i].x, btns[i].y + btns[i].h + 2, win.surf.w, win.surf.h);
                    dirty = 1;
                } else if (br == -1) {
                    dirty = 1;
                }
            }
            int tr = zui_textbox_event(&tb, &ev);
            if (tr == 2) { status = tb.text; dirty = 1; }
            else if (tr == 1) dirty = 1;
        }

        if (dirty) draw_demo(&win, btns, &tb, &menu, status, logo);
    }

    zui_image_destroy(logo);
    zui_win_close(&win);
    return 0;
}
