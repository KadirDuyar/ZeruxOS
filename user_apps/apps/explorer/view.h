/* =============================================================================
 * ZeruX OS — Dosya Gezgini: metin önizleme
 * File: user_apps/apps/explorer/view.h
 * =============================================================================
 */
#ifndef EX_VIEW_H
#define EX_VIEW_H

#include "zui.h"

int  view_open(const char *path);       /* 0 | -1 (errno) */
int  view_active(void);
void view_close(void);
void view_scroll(int lines);
void view_draw(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h);

#endif /* EX_VIEW_H */
