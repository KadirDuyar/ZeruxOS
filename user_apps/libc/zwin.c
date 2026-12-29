/* =============================================================================
 * ZeruX OS — Kullanıcı Alanı Pencere / Olay API Sarmalayıcıları
 * File: user_apps/libc/zwin.c
 * =============================================================================
 */
#include "zwin.h"
#include "syscall.h"
#include "string.h"

static int zw_ret(intptr_t r) {
    if (r < 0) { errno = (int)-r; return -1; }
    return (int)r;
}

int zwin_create(const struct zx_win_create *req) {
    return zw_ret(syscall1(ZX_SYS_WIN_CREATE, (intptr_t)req));
}

int zwin_open(const char *title, int32_t x, int32_t y, int32_t w, int32_t h,
              uint32_t flags, uint32_t layer) {
    struct zx_win_create req;
    memset(&req, 0, sizeof(req));
    req.x = x;
    req.y = y;
    req.w = w;
    req.h = h;
    req.flags = flags;
    req.layer = layer;
    if (title) {
        size_t len = strlen(title);
        if (len >= ZX_WIN_TITLE_MAX) len = ZX_WIN_TITLE_MAX - 1;
        memcpy(req.title, title, len);
        req.title[len] = '\0';
    }
    return zwin_create(&req);
}

int zwin_destroy(int win_id) {
    return zw_ret(syscall1(ZX_SYS_WIN_DESTROY, win_id));
}

int zwin_map(int win_id, struct zx_win_surface *out) {
    return zw_ret(syscall2(ZX_SYS_WIN_MAP, win_id, (intptr_t)out));
}

int zwin_damage(int win_id, const struct zx_rect *rect) {
    return zw_ret(syscall2(ZX_SYS_WIN_DAMAGE, win_id, (intptr_t)rect));
}

int zwin_damage_rect(int win_id, int32_t x, int32_t y, int32_t w, int32_t h) {
    struct zx_rect r = { x, y, w, h };
    return zwin_damage(win_id, &r);
}

int zwin_event(int win_id, struct zx_event *ev, int32_t timeout_ms) {
    return zw_ret(syscall3(ZX_SYS_WIN_EVENT, win_id, (intptr_t)ev, timeout_ms));
}

int zwin_set_title(int win_id, const char *title) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_TITLE, (intptr_t)title));
}

int zwin_set_pos(int win_id, int32_t x, int32_t y) {
    struct zx_rect r = { x, y, 0, 0 };
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_POS, (intptr_t)&r));
}

int zwin_set_size(int win_id, int32_t w, int32_t h) {
    struct zx_rect r = { 0, 0, w, h };
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_SIZE, (intptr_t)&r));
}

int zwin_set_min_size(int win_id, int32_t min_w, int32_t min_h) {
    struct zx_rect r = { 0, 0, min_w, min_h };
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_MIN_SIZE, (intptr_t)&r));
}

int zwin_set_state(int win_id, uint32_t state) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_STATE, (int)state));
}

int zwin_focus(int win_id) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_FOCUS, 0));
}

int zwin_raise(int win_id) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_RAISE, 0));
}

int zwin_minimize(int win_id, int minimized) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_MINIMIZE, minimized ? 0 : 1));
}

int zwin_ask_close(int win_id) { return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_CLOSE, 0)); }

int zwin_set_visible(int win_id, int visible) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_VISIBLE, visible ? 1 : 0));
}

int zwin_set_layer(int win_id, uint32_t layer) {
    return zw_ret(syscall3(ZX_SYS_WIN_SET, win_id, ZX_WIN_SET_LAYER, (int)layer));
}

int zwin_get_screen(struct zx_screen_info *out) {
    return zw_ret(syscall3(ZX_SYS_WIN_GET, -1, ZX_WIN_GET_SCREEN, (intptr_t)out));
}

int zwin_get_mouse(struct zx_mouse_state *out) {
    return zw_ret(syscall3(ZX_SYS_WIN_GET, -1, ZX_WIN_GET_MOUSE, (intptr_t)out));
}

int zwin_grab(const struct zx_grab *g) {
    return zw_ret(syscall3(ZX_SYS_WIN_GET, -1, ZX_WIN_GET_PIXELS, (intptr_t)g));
}

int zwin_get_focused(void) {
    return zw_ret(syscall3(ZX_SYS_WIN_GET, -1, ZX_WIN_GET_FOCUSED, 0));
}

int zwin_get_info(int win_id, struct zx_win_info *out) {
    return zw_ret(syscall3(ZX_SYS_WIN_GET, win_id, ZX_WIN_GET_INFO, (intptr_t)out));
}

int zwin_list(struct zx_win_info *out, int max_count) {
    return zw_ret(syscall3(ZX_SYS_WIN_GET, max_count, ZX_WIN_GET_LIST, (intptr_t)out));
}
