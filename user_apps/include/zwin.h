/* =============================================================================
 * ZeruX OS — Kullanıcı Alanı Pencere / Olay API Sarmalayıcıları
 * File: user_apps/include/zwin.h
 * =============================================================================
 * include/zerux/abi.h içindeki 50..56 numaralı syscall'ları saran ince katman.
 */
#ifndef _ZWIN_H
#define _ZWIN_H

#include <stdint.h>
#include <zerux/abi.h>

int zwin_create(const struct zx_win_create *req);
int zwin_open(const char *title, int32_t x, int32_t y, int32_t w, int32_t h,
              uint32_t flags, uint32_t layer);
int zwin_destroy(int win_id);
int zwin_map(int win_id, struct zx_win_surface *out);
int zwin_damage(int win_id, const struct zx_rect *rect);
int zwin_damage_rect(int win_id, int32_t x, int32_t y, int32_t w, int32_t h);
int zwin_event(int win_id, struct zx_event *ev, int32_t timeout_ms);

int zwin_set_title(int win_id, const char *title);
int zwin_set_pos(int win_id, int32_t x, int32_t y);
int zwin_set_size(int win_id, int32_t w, int32_t h);
int zwin_set_min_size(int win_id, int32_t min_w, int32_t min_h);
int zwin_set_state(int win_id, uint32_t state);
int zwin_focus(int win_id);
int zwin_raise(int win_id);
int zwin_minimize(int win_id, int minimized);
int zwin_ask_close(int win_id);                      /* programa ZX_EV_CLOSE gönderir */
int zwin_set_visible(int win_id, int visible);
int zwin_set_layer(int win_id, uint32_t layer);

int zwin_get_screen(struct zx_screen_info *out);
int zwin_get_mouse(struct zx_mouse_state *out);
int zwin_get_focused(void);
int zwin_grab(const struct zx_grab *g);              /* ekranın kopyası; ZX_CAP_UI_SYSTEM */
int zwin_get_info(int win_id, struct zx_win_info *out);
int zwin_list(struct zx_win_info *out, int max_count);

#endif /* _ZWIN_H */
