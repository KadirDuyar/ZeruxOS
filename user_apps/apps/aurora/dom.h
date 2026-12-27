/* =============================================================================
 * ZeruX OS — Aurora: belge ağacı ve HTML ayrıştırıcı
 * File: user_apps/apps/aurora/dom.h
 * =============================================================================
 * Düğümler ve metinler belge başına iki bellek bloğundadır; boyları kaynağın
 * uzunluğundan hesaplanır ve dom_free() ikisini birden bırakır.
 */
#ifndef AURORA_DOM_H
#define AURORA_DOM_H

#include <stdint.h>
#include "zui.h"

typedef enum {
    T_HTML, T_HEAD, T_BODY, T_TITLE, T_DIV, T_SPAN,
    T_H1, T_H2, T_H3, T_H4, T_H5, T_H6,
    T_P, T_BR, T_HR,
    T_B, T_I, T_U, T_S, T_CODE, T_MARK, T_SMALL, T_PRE, T_QUOTE,
    T_A, T_IMG,
    T_UL, T_OL, T_LI, T_DL, T_DT, T_DD,
    T_TABLE, T_THEAD, T_TBODY, T_TFOOT, T_CAPTION, T_TR, T_TH, T_TD,   /* sıra önemli: tablo aralığı */
    T_TEXT,                       /* etiket değil: metin */
    T_VOID,                       /* meta, link, input...: ağaca girmez */
    T_UNKNOWN                     /* tanınmayan: çocukları satır içi gösterilir */
} dom_tag_t;

typedef struct dom_node {
    dom_tag_t        tag;
    const char      *text;        /* T_TEXT: içerik; yoksa "" */
    const char      *attr;        /* a: href, img: src; yoksa "" */
    const char      *alt;         /* img: alt; yoksa "" */
    int32_t          attr_w, attr_h;   /* img; 0 = belirtilmemiş */
    uint32_t         fg, bg;
    uint8_t          has_fg, has_bg;
    uint8_t          img_tried, img_shared;
    zui_surface_t   *img;
    struct dom_node *first, *last, *next;
} dom_node_t;

typedef struct {
    dom_node_t *node;             /* node[0] = kök */
    int         count, cap;
    char       *str;              /* metin alanı */
    uint32_t    used, size;
    dom_node_t *body;             /* yoksa NULL */
    const char *title;            /* yoksa "" */
} dom_doc_t;

/* NULL yalnızca bellek yetmezse; bozuk HTML her zaman bir ağaç üretir */
dom_doc_t *html_parse(const char *html, uint32_t len);
dom_doc_t *html_from_text(const char *text, uint32_t len);   /* düz metin: tek <pre> */
void       dom_free(dom_doc_t *doc);
int        dom_is_block(dom_tag_t tag);

#endif /* AURORA_DOM_H */
