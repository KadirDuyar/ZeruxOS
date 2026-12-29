/* =============================================================================
 * ZeruX OS — Window Manager (Data Model / Logic Layer)
 * File: kernel/include/window.h
 * =============================================================================
 * This is the "model" half of the Window Manager: window geometry, z-order,
 * focus, and mouse hit-testing (drag-to-move, click-to-focus, close button).
 * It owns no pixels beyond each window's own content surface.
 *
 * The "view" half — actually painting title bars and blitting windows to
 * the screen — lives in compositor.h/.c, which is built entirely on top
 * of this file's public API plus gfx2d.h/framebuffer.h. Keeping the two
 * separate mirrors how every real windowing system is structured (X11's
 * window tree vs. its compositor; Win32's USER vs. DWM).
 *
 * Each window owns an independent gfx_surface_t as its client-area
 * backing store. Applications draw into that surface with gfx2d.h calls
 * exactly like they would draw to the screen — and because it's a small,
 * separate surface, there is no way to accidentally paint outside your
 * own window. That's the entire point of the Surface abstraction from
 * Graphics Stage 1 paying off here.
 * =============================================================================
 */

#ifndef WINDOW_H
#define WINDOW_H

#include <stdint.h>
#include <stdbool.h>
#include <zerux/abi.h>
#include "surface.h"

#define WM_MAX_WINDOWS       ZX_WIN_MAX
#define WM_TITLEBAR_H        24   /* px */
#define WM_BORDER_W          1    /* px, drawn by the compositor around each window */
#define WM_TITLE_MAXLEN      64
#define WM_EVENT_QUEUE_SIZE  64
#define WM_MIN_W             120
#define WM_MIN_H             60

/* Kullanıcı alanında paylaşılan pencere yüzeylerinin haritalandığı bölge */
#define USER_GUI_BASE        (VMM_USER_END - 0x8000000u)
#define USER_GUI_END         (VMM_USER_END - 0x1000000u)

typedef struct window window_t; /* forward declare so callback typedefs can reference it */

typedef void (*wm_destroy_handler_t)(window_t *win);

struct window {
    int32_t  id;              /* == its own slot index; -1 if this slot is free */
    int32_t  x, y;             /* top-left of the WHOLE window (chrome included) */
    int32_t  w, h;              /* WHOLE window size (chrome included)          */
    int32_t  min_w, min_h;      /* en küçük toplam boyut                        */
    char     title[WM_TITLE_MAXLEN];
    gfx_surface_t *content;     /* client area: w x (h - chrome_h)              */
    bool     visible;
    bool     focused;
    bool     dirty;             /* sticky: needs to be included in next compose */
    bool     maximized;
    uint32_t state;             /* ZX_WIN_STATE_*                               */
    uint32_t flags;             /* ZX_WIN_FLAG_*                                */
    uint8_t  layer;             /* ZX_WIN_LAYER_*                               */
    int32_t  orig_x, orig_y, orig_w, orig_h; /* State before maximize */

    /* Kullanıcı alanı (ELF) pencere sahiplenme ve paylaşılan yüzey bilgisi */
    bool     is_user;
    int32_t  owner_pid;         /* kernel penceresi için -1                     */
    void    *owner_pdir;        /* page_directory_t*; süreç ölünce NULL olur    */
    uintptr_t mapped_va;        /* sahip sürecin sanal adresi (0 = haritasız)   */
    uint32_t mapped_bytes;      /* haritalanan sayfa katı bayt sayısı           */
    gfx_surface_t *mapped_surf; /* programın gördüğü yüzey. Boyut değişince content
                                 * yenilenir; eskisi program WIN_MAP çağırana kadar yaşar,
                                 * yoksa çizmekte olan program sayfa hatasıyla ölürdü. */
    uint32_t serial;            /* yuva yeniden kullanılınca değişen kimlik     */
    uint32_t close_asked_ms;    /* okunmamış kapatma isteğinin zamanı (0 = yok) */
    volatile int32_t resize_req_w; /* >0 ise desktop_thread yeniden boyutlandırır */
    volatile int32_t resize_req_h;

    /* Pencere başına halka olay kuyruğu */
    struct zx_event ev_q[WM_EVENT_QUEUE_SIZE];
    uint16_t ev_head;
    uint16_t ev_tail;
    uint32_t ev_dropped;

    void *app_data;             /* sahibinin verisi (pencere nesnesi)        */
    wm_destroy_handler_t on_destroy; /* NULL = nothing to free besides content   */
    volatile bool close_requested;   /* başka bir görev kapatılmasını istedi: yüzeyi
                                      * çizen masaüstü thread'i wm_update() içinde yok eder */
};

void wm_init(void);

/* Creates a window (allocates its content surface) and returns its id
 * (>= 0), or -1 on failure (table full / out of memory). New windows are
 * placed on top of the z-order and given focus. */
int32_t wm_create_window(const char *title, int32_t x, int32_t y, int32_t w, int32_t h);
/* Kullanıcı alanı / katmanlı pencere oluşturma (cw, ch = içerik alanı). */
int32_t wm_create_window_ex(const char *title, int32_t x, int32_t y, int32_t cw, int32_t ch,
                            uint32_t flags, uint32_t layer, bool is_user,
                            int32_t owner_pid, void *owner_pdir);
void wm_destroy_window(int32_t id);

/* Başlık çubuğu yüksekliği (NO_CHROME ise 0). */
int32_t wm_chrome_h(const window_t *win);
/* Küçültme düğmesinin solu: büyütme düğmesi yoksa kapatmanın hemen yanında durur */
int32_t wm_min_button_x(const window_t *win);

/* NULL if id is invalid or the window was destroyed. */
gfx_surface_t *wm_get_content_surface(int32_t id);

window_t *wm_get_window(int32_t id);

void wm_mark_content_damage(int32_t id, int32_t x, int32_t y, int32_t w, int32_t h);

void wm_toggle_maximize(int32_t id);
void wm_minimize_window(int32_t id, bool minimized);
void wm_ask_close(int32_t id);           /* ZX_EV_CLOSE; önceki istek okunmadıysa yenisi eklenmez */
void wm_set_state(int32_t id, uint32_t state);
void wm_set_title(int32_t id, const char *title);
void wm_set_min_size(int32_t id, int32_t min_w, int32_t min_h);
void wm_set_layer(int32_t id, uint32_t layer);
void wm_resize_content(int32_t id, int32_t cw, int32_t ch);

void wm_move_window(int32_t id, int32_t new_x, int32_t new_y);
void wm_focus_window(int32_t id);           /* raises to front of z-order        */
bool     wm_escape_fullscreen(int32_t id);      /* Esc basılmadan önce: true ise tam ekran pencere arkaya alındı, tuş verilmez */
void wm_raise_window(int32_t id);
void wm_show_window(int32_t id, bool visible);

/* Olay kuyruğu (kilitli, asla beklemez) */
int32_t  wm_push_event(int32_t id, const struct zx_event *ev);
int32_t  wm_pop_event(int32_t id, struct zx_event *out);
uint32_t wm_get_dropped_events(int32_t id);

/* Belirli katmanda en az bir canlı kullanıcı penceresi var mı? */
bool wm_has_user_layer(uint32_t layer);

/* Ekranın, kenarlara yapışık çubuklardan (TASKBAR katmanı) kalan kısmı */
void wm_work_area(struct zx_rect *out);

/* Sahip süreçteki eşlemeyi kaldırır; boyut değişiminden kalan eski yüzeyi serbest bırakır. */
void wm_unmap_owner_surface(window_t *win);

/* Süreç bitiyor, öldürülüyor ya da execve ile görüntü değiştiriyor: pencerelerinin
 * eşlemesini kaldırır ve kapatma kuyruğuna alır. Sayfa dizini serbest kalmadan ÖNCE çağrılır. */
void wm_release_owner_windows(int32_t owner_pid);

/* Kernel nesnesi olan pencereler (syscall.c) için. on_destroy, yüzey serbest kalmadan
 * hemen önce çağrılır; app_data orada bırakılır. */
void  wm_set_app_data(int32_t id, void *data);
void  wm_set_destroy_handler(int32_t id, wm_destroy_handler_t handler);

int32_t wm_get_focused(void);

/* Direct access to a window's full record by id (not just its content
 * surface) — apps that keep their own per-window state (e.g. a File
 * Explorer's current path) use this to read live geometry/focus/visible
 * without duplicating that bookkeeping themselves. NULL if id is invalid
 * or the window has been destroyed. */
window_t *wm_get_window(int32_t id);

/* Topmost visible window whose whole-window rect contains (x,y), or -1. */
int32_t wm_window_at(int32_t x, int32_t y);

/* Direct read access for the compositor: number of live z-order slots and
 * the window at z-order position i (0 = bottom/back, count-1 = top/front). */
uint32_t   wm_get_zorder_count(void);
window_t  *wm_get_window_by_zorder(uint32_t index);

/* Reads mouse_x / mouse_y / mouse_left_btn (mouse.h) and the keyboard
 * queue (keyboard.h) once per call. Handles click-to-focus, drag-by-
 * titlebar, the close button, and queues mouse and key events to the program
 * that owns the window. Call once per frame, before compositor_compose(). */
void wm_update(void);

#endif /* WINDOW_H */
