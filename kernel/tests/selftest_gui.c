/* =============================================================================
 * ZeruX OS — Kernel GUI API Testleri (Adım 1)
 * File: kernel/tests/selftest_gui.c
 * =============================================================================
 * Paylaşılan yüzey hizalaması, katman sırası, küçültme/geri getirme,
 * dolu olay kuyruğu davranışı ve 40 kez pencere aç/kapat testi.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <zerux/abi.h>
#include "window.h"
#include "surface.h"
#include "cpu.h"
#include "pmm.h"
#include "vmm.h"
#include "object.h"
#include "framebuffer.h"

void selftest_gui_api(bool (*chk)(bool cond, const char *what)) {
    /* 1. Paylaşılan yüzey: sayfa hizalı, taşma korumalı */
    gfx_surface_t *s = surface_create_shared(320, 200);
    bool aligned = s && s->is_shared && s->pixels && (((uintptr_t)s->pixels & 0xFFFu) == 0);
    bool size_ok = s && s->byte_size >= 320u * 200u * 4u && (s->byte_size & 0xFFFu) == 0;
    chk(aligned && size_ok, "paylasilan yuzey 4KB hizali ve sayfa kati");
    surface_destroy(s);
    chk(surface_create_shared(0, 10) == NULL && surface_create_shared(5000, 10) == NULL,
        "gecersiz yuzey boyutu reddedilir");

    /* 2. 40 kez kullanıcı tipi pencere aç/kapat (gizli, çizim yarışsız) */
    uint32_t free0 = pmm_get_free_blocks();
    bool cycle_ok = true;
    for (int i = 0; i < 40; i++) {
        uint32_t fl = irq_save();
        int32_t id = wm_create_window_ex("gstest", 20, 20, 160, 100,
                                         ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL, true, 9999, NULL);
        if (id >= 0) {
            window_t *w = wm_get_window(id);
            if (!w || !w->content || !w->content->is_shared) cycle_ok = false;
            wm_mark_content_damage(id, 0, 0, 50, 50);
            wm_set_title(id, "yeni");
            wm_destroy_window(id);
        } else {
            cycle_ok = false;
        }
        irq_restore(fl);
        if (!cycle_ok) break;
    }
    /* Diğer görevler de çerçeve alıp verir; asıl sızıntı 40 x 16 sayfa olurdu */
    chk(cycle_ok && pmm_get_free_blocks() + 64 > free0, "40 paylasilan pencere ac/kapat, bellek geri geldi");

    /* 2b. Haritalı pencere boyut değiştirince eski yüzey program WIN_MAP çağırana kadar yaşar */
    page_directory_t *pd = vmm_create_user_dir();
    if (pd) {
        uint32_t f2 = irq_save();
        int32_t id = wm_create_window_ex("gsmap", 0, 0, 160, 100, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL, true, 9997, pd);
        window_t *w = wm_get_window(id);
        bool map_ok = false, resize_ok = false, dead_ok = false;
        if (w) {
            uintptr_t phys = vmm_get_physical_address(vmm_get_kernel_page_directory(), (uintptr_t)w->content->pixels);
            uint32_t fl_u = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_SHARED;
            map_ok = true;
            for (uint32_t o = 0; o < w->content->byte_size; o += VMM_PAGE_SIZE)
                if (vmm_map_page(pd, USER_GUI_BASE + o, phys + o, fl_u) != 0) map_ok = false;
            w->mapped_va = USER_GUI_BASE;
            w->mapped_bytes = w->content->byte_size;
            w->mapped_surf = w->content;

            gfx_surface_t *seen = w->content;
            seen->pixels[0] = 0x00ABCDEFu;
            wm_resize_content(id, 200, 150);
            wm_resize_content(id, 220, 160);
            struct zx_event e;
            int n = 0;
            while (wm_pop_event(id, &e) == 1) if (e.type == ZX_EV_RESIZE) { n++; resize_ok = e.x == 220 && e.y == 160; }
            resize_ok = resize_ok && n == 1 && w->mapped_surf == seen && w->content != seen &&
                        w->content->pixels[0] == 0x00ABCDEFu &&
                        vmm_get_physical_address(pd, USER_GUI_BASE) == phys;
            /* Süreç ölürse eşleme kalkar, pencere kapanma kuyruğuna girer */
            wm_release_owner_windows(9997);
            dead_ok = w->close_requested && !w->owner_pdir && !w->mapped_surf &&
                      vmm_get_physical_address(pd, USER_GUI_BASE) == 0;
            wm_destroy_window(id);
        }
        irq_restore(f2);
        chk(map_ok && resize_ok, "boyut degisince program eski yuzeyi gormeye devam eder, tek RESIZE gelir");
        chk(dead_ok, "olen programin eslemesi kalkar, penceresi kapanir");
        vmm_free_dir(pd);
    } else {
        chk(false, "sayfa dizini olusturuldu");
    }

    /* 3. Katman sırası: DESKTOP < NORMAL < TASKBAR */
    uint32_t fl = irq_save();
    int32_t id_task = wm_create_window_ex("bar", 0, 0, 100, 30,
                                          ZX_WIN_FLAG_HIDDEN | ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS,
                                          ZX_WIN_LAYER_TASKBAR, true, 9998, NULL);
    int32_t id_norm = wm_create_window_ex("app", 10, 40, 120, 80,
                                          ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL, true, 9998, NULL);
    int32_t id_desk = wm_create_window_ex("bg", 0, 0, 100, 100,
                                          ZX_WIN_FLAG_HIDDEN | ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS,
                                          ZX_WIN_LAYER_DESKTOP, true, 9998, NULL);
    wm_raise_window(id_desk);
    wm_raise_window(id_norm);

    int pos_desk = -1, pos_norm = -1, pos_task = -1;
    uint32_t zc = wm_get_zorder_count();
    for (uint32_t i = 0; i < zc; i++) {
        window_t *w = wm_get_window_by_zorder(i);
        if (!w) continue;
        if (w->id == id_desk) pos_desk = (int)i;
        if (w->id == id_norm) pos_norm = (int)i;
        if (w->id == id_task) pos_task = (int)i;
    }
    chk(pos_desk >= 0 && pos_norm > pos_desk && pos_task > pos_norm,
        "katman sirasi: DESKTOP < NORMAL < TASKBAR");

    /* Tam ekran: odaktayken çubuğun önünde, odak gidince odağı alanın altında */
    int32_t id_full = wm_create_window_ex("full", 5, 5, 50, 50, ZX_WIN_FLAG_FULLSCREEN, ZX_WIN_LAYER_NORMAL, true, 9998, NULL);
    window_t *fs = wm_get_window(id_full);
    gfx_surface_t *scr = fb_get_screen_surface();
    bool full_ok = fs && scr && fs->x == 0 && fs->y == 0 && fs->w == (int32_t)scr->width && fs->h == (int32_t)scr->height &&
                   wm_get_window_by_zorder(wm_get_zorder_count() - 1) == fs;
    if (fs) {
        struct zx_event esc = { 0 };
        esc.type = ZX_EV_KEY_DOWN;
        esc.a = ZX_KEY_ESC;
        bool read_ok = !wm_escape_fullscreen(id_full);           /* kuyrukta Esc yok: tuş programa gider */
        wm_push_event(id_full, &esc);
        bool stuck_ok = wm_escape_fullscreen(id_full) && !fs->focused && fs->layer == ZX_WIN_LAYER_NORMAL;
        wm_focus_window(id_full);
        full_ok = full_ok && read_ok && stuck_ok && fs->focused && fs->layer == ZX_WIN_LAYER_TASKBAR;
        wm_show_window(id_norm, true);
        wm_focus_window(id_norm);
        uint32_t at_full = 0, at_norm = 0, at_task = 0;
        for (uint32_t i = 0; i < wm_get_zorder_count(); i++) {
            window_t *w = wm_get_window_by_zorder(i);
            if (w == fs) at_full = i;
            if (w && w->id == id_norm) at_norm = i;
            if (w && w->id == id_task) at_task = i;
        }
        full_ok = full_ok && at_full < at_norm && at_norm < at_task;
        wm_destroy_window(id_full);
    }
    chk(full_ok, "tam ekran pencere: odaktayken en ustte, odak gidince iner; Esc okumayan program ekrani kilitlemez");

    /* 4. Küçültme ve geri yükleme */
    struct zx_event cev;
    while (wm_pop_event(id_norm, &cev) == 1) { }
    wm_ask_close(id_norm);
    wm_ask_close(id_norm);
    chk(wm_pop_event(id_norm, &cev) == 1 && cev.type == ZX_EV_CLOSE && wm_pop_event(id_norm, &cev) == 0, "kapatma istegi programa bir kez gider");
    wm_minimize_window(id_norm, true);
    window_t *wn = wm_get_window(id_norm);
    bool min_ok = wn && wn->state == ZX_WIN_STATE_MINIMIZED && !wn->visible;
    wm_minimize_window(id_norm, false);
    bool res_ok = wn && wn->state == ZX_WIN_STATE_NORMAL && wn->visible;
    chk(min_ok && res_ok, "kucultme ve geri getirme durumu");

    /* 5. Dolu olay kuyruğu: eski MOUSE_MOVE düşer, kritik CLOSE korunur */
    struct zx_event ev;
    for (int i = 0; i < WM_EVENT_QUEUE_SIZE + 20; i++) {
        ev.type = ZX_EV_MOUSE_MOVE;
        ev.win_id = id_norm;
        ev.x = i; ev.y = i; ev.a = 0; ev.b = 0; ev.mods = 0;
        wm_push_event(id_norm, &ev);
    }
    uint32_t dropped = wm_get_dropped_events(id_norm);
    ev.type = ZX_EV_CLOSE;
    ev.x = 0; ev.y = 0;
    wm_push_event(id_norm, &ev);

    bool saw_close = false;
    while (wm_pop_event(id_norm, &ev) == 1) {
        if (ev.type == ZX_EV_CLOSE) saw_close = true;
    }
    chk(dropped > 0 && saw_close, "dolu olay kuyrugu fare hareketini dusurur, CLOSE korunur");

    wm_destroy_window(id_desk);
    wm_destroy_window(id_norm);
    wm_destroy_window(id_task);

    /* 6. Kenara yapışık çubuk yer ayırır; ortadaki açılır menü ve gizli çubuk ayırmaz */
    gfx_surface_t *screen = fb_get_screen_surface();
    int32_t sw = screen ? (int32_t)screen->width : 1024, sh = screen ? (int32_t)screen->height : 768;
    const uint32_t bare = ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS;
    struct zx_rect a0, a1, a2;
    wm_work_area(&a0);
    int32_t pop = wm_create_window_ex("menu", 50, 200, 100, 100, bare, ZX_WIN_LAYER_TASKBAR, true, 9996, NULL);
    int32_t hid = wm_create_window_ex("gizli", 0, sh - 200, sw, 200, bare | ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_TASKBAR, true, 9996, NULL);
    int32_t flt = wm_create_window_ex("dock", 300, sh - 90, 200, 90, bare, ZX_WIN_LAYER_TASKBAR, true, 9996, NULL);
    wm_work_area(&a1);
    int32_t dock = wm_create_window_ex("cubuk", 0, sh - 150, sw, 150, bare, ZX_WIN_LAYER_TASKBAR, true, 9996, NULL);
    int32_t app = wm_create_window_ex("app", 40, 100, 200, 120, 0, ZX_WIN_LAYER_NORMAL, true, 9996, NULL);
    wm_work_area(&a2);
    bool made = pop >= 0 && flt >= 0 && hid >= 0 && dock >= 0 && app >= 0;
    chk(made && a1.y == a0.y && a1.h == a0.h && a2.y == a0.y && a2.y + a2.h == sh - 150,
        "calisma alani: yalnizca ekran boyu, gorunur cubuk yer ayirir; dock ayirmaz");
    bool full = false;
    if (made) {
        window_t *w = wm_get_window(app);
        wm_toggle_maximize(app);
        full = w->y == a2.y && w->y + w->h == sh - 150 && w->w == sw;
        wm_toggle_maximize(app);
        full = full && w->x == 40 && w->y == 100 && w->w == 200;
        wm_move_window(app, 40, sh);
        full = full && w->y + WM_TITLEBAR_H == sh - 150;
    }
    chk(full, "calisma alani: buyutulen ve tasinan pencere cubugun altina girmez");
    window_t sized = { .x = 100, .w = 300 }, fixed = { .x = 100, .w = 300, .flags = ZX_WIN_FLAG_NO_RESIZE };
    chk(wm_min_button_x(&sized) == 400 - 3 * WM_TITLEBAR_H && wm_min_button_x(&fixed) == 400 - 2 * WM_TITLEBAR_H,
        "baslik: buyutme dugmesi yoksa yerinde bosluk kalmaz");

    /* 7. Öne getir, küçült, geri getir: üst çubuk ve dock bunları kullanır */
    int32_t app2 = wm_create_window_ex("app2", 60, 100, 200, 120, 0, ZX_WIN_LAYER_NORMAL, true, 9996, NULL);
    bool cyc = false;
    if (made && app2 >= 0) {
        window_t *w = wm_get_window(app);
        wm_focus_window(app);
        cyc = w->focused && !wm_get_window(app2)->focused;
        wm_minimize_window(app, true);
        cyc = cyc && !w->focused && wm_get_window(app2)->focused;
        wm_focus_window(app);
        cyc = cyc && w->focused && w->visible && w->state == ZX_WIN_STATE_NORMAL;
    }
    chk(cyc, "odak: one getir, kucult, geri getir");
    int32_t ids[] = { app2, app, dock, hid, pop, flt };
    for (uint32_t i = 0; i < 6; i++) if (ids[i] >= 0) wm_destroy_window(ids[i]);
    irq_restore(fl);
}
