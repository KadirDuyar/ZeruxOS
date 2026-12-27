/* =============================================================================
 * ZeruX OS — Aurora: yerleşim
 * File: user_apps/apps/aurora/layout.h
 * =============================================================================
 * Ağacı belge koordinatlarında düz bir çizim listesine çevirir. Kaydırma yalnızca
 * layout_paint()'i etkiler; liste genişlik ya da bir resim değişince yeniden kurulur.
 */
#ifndef AURORA_LAYOUT_H
#define AURORA_LAYOUT_H

#include "dom.h"

enum { IT_TEXT, IT_RECT, IT_CELL, IT_DOT, IT_NUMBER, IT_IMAGE };
enum { F_BOLD = 1, F_UNDER = 2, F_STRIKE = 4, F_BG = 8 };

typedef struct {
    uint8_t           kind, flags;
    int32_t           x, y, w, h;
    uint32_t          fg, bg;
    const char       *text;      /* IT_TEXT: belgenin metin alanında, '\0' ile bitmez */
    int32_t           len;       /* IT_TEXT: bayt; IT_NUMBER: sayı */
    const dom_node_t *node;      /* IT_IMAGE */
    const dom_node_t *link;      /* tıklanınca açılacak <a>, yoksa NULL */
} item_t;

typedef struct {
    item_t  *item;
    int      count, cap;
    int32_t  height;
    uint32_t bg;
} layout_t;

void layout_build(layout_t *l, const dom_doc_t *doc, int32_t width);
void layout_free(layout_t *l);
/* Belgenin scroll'dan başlayan bölümünü yüzeyde y = top .. top + view_h aralığına çizer */
void layout_paint(const layout_t *l, zui_surface_t *s, int32_t top, int32_t view_h, int32_t scroll,
                  const dom_node_t *hover);
const dom_node_t *layout_link_at(const layout_t *l, int32_t x, int32_t y);

#endif /* AURORA_LAYOUT_H */
