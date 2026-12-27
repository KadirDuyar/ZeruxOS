/* =============================================================================
 * ZeruX OS — Masaüstü simgeleri ve görev çubuğu
 * File: kernel/include/desktop_ui.h
 * =============================================================================
 */

#ifndef DESKTOP_UI_H
#define DESKTOP_UI_H

#include <stdint.h>
#include <stdbool.h>
#include "surface.h"

#define TASKBAR_HEIGHT 36

void desktop_ui_init(void);

/* Draws desktop background elements (icons) to the screen */
void desktop_ui_draw_bg(gfx_surface_t *screen, int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1);

/* Draws foreground elements (taskbar) to the screen */
void desktop_ui_draw_fg(gfx_surface_t *screen, int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1);

/* Görev çubuğunda görünen bir şey (saat, ağ, pencere listesi, fare vurgusu) son çağrıdan beri değişti mi? */
bool desktop_ui_bar_changed(void);

/* Pencerenin görev çubuğundaki düğmesi; çubukta yoksa false */
bool desktop_ui_window_button(int32_t win_id, int32_t *x, int32_t *w);

/* Returns true if the click was absorbed by the desktop UI (taskbar, icons) */
bool desktop_ui_handle_click(int32_t x, int32_t y);

/* Görev çubuğuna sağ tık; çubuk dışındaysa false */
bool desktop_ui_handle_right_click(int32_t x, int32_t y);

#endif /* DESKTOP_UI_H */
