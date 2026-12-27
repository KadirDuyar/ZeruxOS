/* =============================================================================
 * ZeruX OS — Aurora: yerleşim ve çizim
 * File: user_apps/apps/aurora/layout.c
 * =============================================================================
 */
#include "layout.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"

#define CW         8                  /* harf genişliği */
#define CH         16                 /* harf yüksekliği */
#define LINE_H     18
#define PAGE_PAD   12
#define BLOCK_MIN  64                 /* iç içe girintide bile kalan en az genişlik */
#define CELL_MIN   56
#define COLS_MAX   12
#define ITEMS_MAX  40000
#define IMG_H_MAX  20000

#define C_PAGE     0xFAFAFAu
#define C_TEXT     0x1A1A1Au
#define C_LINK     0x0645ADu
#define C_LINK_HOT 0xCC3300u
#define C_RULE     0xCCCCCCu
#define C_BULLET   0x555555u
#define C_CODE     0xCC2200u
#define C_CODE_BG  0xF0F0F0u
#define C_MARK_BG  0xFFFF88u
#define C_QUOTE    0x444444u
#define C_QUOTE_BG 0xF5F5F5u
#define C_BAR      0xAAAAABu
#define C_SMALL    0x666666u
#define C_TH_BG    0xE0E8F0u

typedef struct {
    layout_t *out;
    int32_t   x0, x1;                 /* satırın sınırları */
    int32_t   cx, y;                  /* imleç */
    int32_t   line_h;                 /* açık satırın yüksekliği, 0 = boş */
    int32_t   gap;                    /* sıradaki içerikten önceki boşluk (komşu boşlukların büyüğü) */
    int       space;                  /* sıradaki kelimeden önce boşluk var */
} ctx_t;

typedef struct {
    uint32_t          fg, bg;
    uint8_t           flags, pre;
    const dom_node_t *link;
} style_t;

static void flow(ctx_t *c, const dom_node_t *parent, const style_t *st);

/* ── Liste ──────────────────────────────────────────────────────────────── */

/* Yeni öğenin sırası; bellek ya da sınır dolarsa -1 (sayfanın kalanı çizilmez) */
static int add(ctx_t *c, int kind, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t fg) {
    layout_t *l = c->out;
    if (l->count == l->cap) {
        int cap = l->cap ? l->cap * 2 : 512;
        item_t *p = l->count < ITEMS_MAX ? realloc(l->item, (size_t)cap * sizeof(item_t)) : 0;
        if (!p) return -1;
        l->item = p;
        l->cap = cap;
    }
    item_t *it = &l->item[l->count];
    memset(it, 0, sizeof(*it));
    it->kind = (uint8_t)kind;
    it->x = x; it->y = y; it->w = w; it->h = h;
    it->fg = fg;
    return l->count++;
}

/* ── Satır ──────────────────────────────────────────────────────────────── */

static void end_line(ctx_t *c) {
    c->y += c->line_h;
    c->cx = c->x0;
    c->line_h = c->space = 0;
}

static void need_gap(ctx_t *c, int32_t n) {
    end_line(c);
    if (c->gap < n) c->gap = n;
}

static void use_gap(ctx_t *c) { c->y += c->gap; c->gap = 0; }

static void line_break(ctx_t *c) {                /* <br> ve <pre> içindeki satır sonu */
    use_gap(c);
    if (!c->line_h) c->line_h = LINE_H;
    end_line(c);
}

static void put_text(ctx_t *c, const style_t *st, const char *p, int32_t bytes, int32_t cols, int32_t lead) {
    layout_t *l = c->out;
    item_t *last = l->count ? &l->item[l->count - 1] : 0;
    /* Aynı satırda süren aynı biçimli metin tek öğe olur */
    if (last && last->kind == IT_TEXT && last->y == c->y && last->x + last->w == c->cx && last->flags == st->flags &&
        last->fg == st->fg && last->link == st->link && last->text + last->len + (lead ? 1 : 0) == p &&
        (!lead || last->text[last->len] == ' ')) {
        last->len += bytes + (lead ? 1 : 0);
        last->w += lead + cols * CW;
    } else {
        int i = add(c, IT_TEXT, c->cx + lead, c->y, cols * CW, CH, st->fg);
        if (i >= 0) {
            item_t *it = &l->item[i];
            it->text = p;
            it->len = bytes;
            it->flags = st->flags;
            it->bg = st->bg;
            it->link = st->link;
        }
    }
    c->cx += lead + cols * CW;
    if (c->line_h < LINE_H) c->line_h = LINE_H;
    c->space = 0;
}

/* Satıra sığmayan kelime alta iner; satırdan uzun kelime harf sınırından bölünür */
static void put_word(ctx_t *c, const style_t *st, const char *p, const char *end, int32_t cols) {
    int32_t lead = c->space && c->line_h ? CW : 0;
    use_gap(c);
    if (c->line_h && c->cx + lead + cols * CW > c->x1) { end_line(c); lead = 0; }
    int32_t fit = (c->x1 - c->x0) / CW;
    if (fit < 1) fit = 1;
    while (cols > fit) {                          /* yalnızca satır başında olur */
        const char *q = zui_utf8_skip(p, fit);
        put_text(c, st, p, (int32_t)(q - p), fit, 0);
        end_line(c);
        p = q;
        cols -= fit;
    }
    put_text(c, st, p, (int32_t)(end - p), cols, lead);
}

static void put_string(ctx_t *c, const style_t *st, const char *p) {
    while (*p) {
        if (*p == '\n' && st->pre) { line_break(c); p++; continue; }
        if (*p == '\r' || (!st->pre && (*p == ' ' || *p == '\t' || *p == '\n'))) {
            if (*p != '\r' || !st->pre) c->space = 1;
            p++;
            continue;
        }
        const char *q = p;
        int32_t cols = 0;
        while (*q && *q != '\n' && *q != '\r' && (st->pre || (*q != ' ' && *q != '\t'))) { zui_utf8_next(&q); cols++; }
        put_word(c, st, p, q, cols);
        p = q;
    }
}

static void put_image(ctx_t *c, const style_t *st, const dom_node_t *n) {
    int32_t w = n->attr_w, h = n->attr_h, room = c->x1 - c->x0;
    if (n->img) {
        if (!w && !h) { w = n->img->w; h = n->img->h; }
        else if (!w)  w = n->img->w * h / n->img->h;
        else if (!h)  h = n->img->h * w / n->img->w;
    } else {
        if (!w) w = zui_text_width(n->alt) + 16 < 48 ? 48 : zui_text_width(n->alt) + 16;
        if (!h) h = 24;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (h > IMG_H_MAX) h = IMG_H_MAX;
    if (room < 1) room = 1;
    if (w > room) {
        if (n->img) h = h * (room * 100 / w) / 100;
        if (h < 1) h = 1;
        w = room;
    }
    int32_t lead = c->space && c->line_h ? CW : 0;
    use_gap(c);
    if (c->line_h && c->cx + lead + w > c->x1) { end_line(c); lead = 0; }
    int i = add(c, IT_IMAGE, c->cx + lead, c->y, w, h, st->link ? C_LINK : C_TEXT);
    if (i >= 0) { c->out->item[i].node = n; c->out->item[i].link = st->link; }
    c->cx += lead + w;
    if (c->line_h < h + 2) c->line_h = h + 2;
    c->space = 0;
}

/* ── Bloklar ────────────────────────────────────────────────────────────── */

static void put_block(ctx_t *c, const dom_node_t *n, const style_t *parent, int number) {
    static const uint32_t HEAD_FG[6] = { 0x0D0D2E, 0x1A2E4A, 0x1A4A2E, 0x2E1A4A, 0x555577, 0x777799 };
    style_t st = *parent;
    int32_t x0 = c->x0, x1 = c->x1, gap = 0;
    int box = -1, painted = n->has_bg;
    uint32_t bg = n->bg;

    st.flags &= (uint8_t)~F_BG;                   /* satır içi zemin bloğa taşınmaz */
    if (n->tag >= T_H1 && n->tag <= T_H6) {
        st.fg = HEAD_FG[n->tag - T_H1];
        st.flags |= F_BOLD;
        gap = 12;
    }
    if (n->tag == T_P || n->tag == T_DL) gap = 8;
    if (n->tag == T_UL || n->tag == T_OL) gap = 6;
    if (n->tag == T_LI) gap = 2;
    if (n->tag == T_DT || n->tag == T_CAPTION) st.flags |= F_BOLD;
    if (n->tag == T_PRE || n->tag == T_QUOTE) {
        gap = 8;
        if (!painted) bg = n->tag == T_PRE ? C_CODE_BG : C_QUOTE_BG;
        painted = 1;
        if (n->tag == T_PRE) st.pre = 1;
        else st.fg = C_QUOTE;
    }
    if (n->has_fg) st.fg = n->fg;

    need_gap(c, gap);
    if (painted && n->tag != T_BODY) {            /* gövdenin zemini tüm sayfadır */
        use_gap(c);
        box = add(c, IT_RECT, x0, c->y, x1 - x0, 0, bg);
        if (n->tag == T_QUOTE) add(c, IT_RECT, x0, c->y, 4, 0, C_BAR);
        c->x0 += 6;
        c->x1 -= 6;
        c->y += 4;
    }
    if (n->tag == T_LI || n->tag == T_DD) c->x0 += 24;
    if (n->tag == T_QUOTE) c->x0 += 8;
    if (c->x1 - c->x0 < BLOCK_MIN) c->x1 = c->x0 + BLOCK_MIN;
    c->cx = c->x0;
    if (n->tag == T_LI) {
        use_gap(c);
        if (!number) add(c, IT_DOT, c->x0 - 12, c->y + CH / 2 - 2, 5, 5, C_BULLET);
        else {
            int i = add(c, IT_NUMBER, c->x0 - 26, c->y, 24, CH, C_BULLET);
            if (i >= 0) c->out->item[i].len = number;
        }
    }

    flow(c, n, &st);
    end_line(c);
    if (n->tag == T_LI && !n->first) c->y += LINE_H;
    if (box >= 0) {
        item_t *it = &c->out->item[box];
        c->gap = 0;
        c->y += 4;
        it->h = c->y - it->y;
        if (n->tag == T_QUOTE && box + 1 < c->out->count) it[1].h = it->h;
    }
    c->x0 = c->cx = x0;
    c->x1 = x1;
    need_gap(c, gap);
}

/* ── Tablo: eşit genişlikte sütunlar ────────────────────────────────────── */

static int is_section(dom_tag_t t) { return t == T_THEAD || t == T_TBODY || t == T_TFOOT; }

static int table_cols(const dom_node_t *n) {
    int most = 0;
    for (const dom_node_t *r = n->first; r; r = r->next) {
        int k = 0;
        if (is_section(r->tag)) k = table_cols(r);
        else if (r->tag == T_TR) for (const dom_node_t *d = r->first; d; d = d->next) k += d->tag == T_TD || d->tag == T_TH;
        if (k > most) most = k;
    }
    return most;
}

static void put_row(ctx_t *c, const dom_node_t *tr, const style_t *parent, int cols) {
    int32_t x0 = c->x0, x1 = c->x1, cw = (x1 - x0) / cols;
    int cell[COLS_MAX];
    const dom_node_t *d = tr->first;
    while (d) {                                   /* fazla hücreler alt satıra sarar */
        int32_t top = c->y, bottom = top;
        int n = 0;
        for (; d && n < cols; d = d->next) {
            if (d->tag != T_TD && d->tag != T_TH) continue;
            style_t st = *parent;
            if (tr->has_fg) st.fg = tr->fg;
            if (d->has_fg) st.fg = d->fg;
            if (d->tag == T_TH) st.flags |= F_BOLD;
            int32_t x = x0 + n * cw;
            cell[n] = add(c, IT_CELL, x, top, cw + 1, 0, C_RULE);
            if (cell[n] >= 0 && (d->has_bg || tr->has_bg || d->tag == T_TH)) {
                c->out->item[cell[n]].flags = F_BG;
                c->out->item[cell[n]].bg = d->has_bg ? d->bg : tr->has_bg ? tr->bg : C_TH_BG;
            }
            c->x0 = c->cx = x + 6;
            c->x1 = x + cw - 6;
            c->y = top + 4;
            flow(c, d, &st);
            end_line(c);
            c->gap = 0;
            if (c->y + 4 > bottom) bottom = c->y + 4;
            n++;
        }
        for (int i = 0; i < n; i++) if (cell[i] >= 0) c->out->item[cell[i]].h = bottom - top + 1;
        c->y = bottom;
    }
    c->x0 = c->cx = x0;
    c->x1 = x1;
}

static void put_rows(ctx_t *c, const dom_node_t *n, const style_t *st, int cols) {
    for (const dom_node_t *r = n->first; r; r = r->next) {
        if (r->tag == T_CAPTION) { put_block(c, r, st, 0); use_gap(c); }
        else if (r->tag == T_TR) put_row(c, r, st, cols);
        else if (is_section(r->tag)) put_rows(c, r, st, cols);
    }
}

static void put_table(ctx_t *c, const dom_node_t *n, const style_t *parent) {
    style_t st = *parent;
    int cols = table_cols(n), room = (c->x1 - c->x0) / CELL_MIN;
    if (cols > COLS_MAX) cols = COLS_MAX;
    if (cols > room) cols = room;
    if (cols < 1) cols = 1;
    st.flags &= (uint8_t)~F_BG;
    if (n->has_fg) st.fg = n->fg;
    need_gap(c, 8);
    use_gap(c);
    int box = n->has_bg ? add(c, IT_RECT, c->x0, c->y, c->x1 - c->x0, 0, n->bg) : -1;
    put_rows(c, n, &st, cols);
    if (box >= 0) c->out->item[box].h = c->y - c->out->item[box].y;
    need_gap(c, 8);
}

/* ── Ağaç ───────────────────────────────────────────────────────────────── */

static void put_inline(ctx_t *c, const dom_node_t *n, const style_t *parent) {
    style_t st = *parent;
    switch (n->tag) {
        case T_B: case T_I: st.flags |= F_BOLD; break;                /* eğik yazı tipi yok */
        case T_U:           st.flags |= F_UNDER; break;
        case T_S:           st.flags |= F_STRIKE; break;
        case T_SMALL:       st.fg = C_SMALL; break;
        case T_CODE:        st.fg = C_CODE; st.bg = C_CODE_BG; st.flags |= F_BG; break;
        case T_MARK:        st.fg = 0x111111; st.bg = C_MARK_BG; st.flags |= F_BG; break;
        case T_A:           if (n->attr[0]) { st.fg = C_LINK; st.flags |= F_UNDER; st.link = n; } break;
        default: break;
    }
    if (n->has_fg) st.fg = n->fg;
    if (n->has_bg) { st.bg = n->bg; st.flags |= F_BG; }
    flow(c, n, &st);
}

static void flow(ctx_t *c, const dom_node_t *parent, const style_t *st) {
    int number = 0;
    for (const dom_node_t *n = parent->first; n; n = n->next) {
        switch (n->tag) {
            case T_TEXT:  put_string(c, st, n->text); break;
            case T_BR:    line_break(c); break;
            case T_IMG:   put_image(c, st, n); break;
            case T_TABLE: put_table(c, n, st); break;
            case T_HEAD: case T_TITLE: break;
            case T_HR:
                need_gap(c, 8);
                use_gap(c);
                add(c, IT_RECT, c->x0, c->y, c->x1 - c->x0, 1, C_RULE);
                c->y++;
                c->gap = 8;
                break;
            default:
                if (!dom_is_block(n->tag)) put_inline(c, n, st);
                else put_block(c, n, st, n->tag == T_LI && parent->tag == T_OL ? ++number : 0);
        }
    }
}

void layout_free(layout_t *l) {
    free(l->item);
    memset(l, 0, sizeof(*l));
}

void layout_build(layout_t *l, const dom_doc_t *doc, int32_t width) {
    layout_free(l);
    l->bg = C_PAGE;
    if (!doc) return;
    if (doc->body && doc->body->has_bg) l->bg = doc->body->bg;
    ctx_t c = { l, PAGE_PAD, width - PAGE_PAD, PAGE_PAD, 8, 0, 0, 0 };
    if (c.x1 - c.x0 < BLOCK_MIN) c.x1 = c.x0 + BLOCK_MIN;
    style_t st = { C_TEXT, 0, 0, 0, 0 };
    flow(&c, &doc->node[0], &st);
    end_line(&c);
    l->height = c.y + 16;
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void paint_text(zui_surface_t *s, const item_t *it, int32_t y, uint32_t fg) {
    int32_t x = it->x;
    for (const char *p = it->text, *end = p + it->len; p < end; x += CW) {
        uint32_t cp = zui_utf8_next(&p);
        zui_draw_glyph(s, x, y, cp, fg, it->bg, it->flags & F_BG);
    }
    if (it->flags & F_BOLD) {
        x = it->x + 1;
        for (const char *p = it->text, *end = p + it->len; p < end; x += CW) zui_draw_glyph(s, x, y, zui_utf8_next(&p), fg, 0, 0);
    }
    if (it->flags & F_UNDER)  zui_fill_rect(s, it->x, y + CH - 1, it->w, 1, fg);
    if (it->flags & F_STRIKE) zui_fill_rect(s, it->x, y + CH / 2, it->w, 1, fg);
}

void layout_paint(const layout_t *l, zui_surface_t *s, int32_t top, int32_t view_h, int32_t scroll,
                  const dom_node_t *hover) {
    char num[16];
    zui_set_clip(s, 0, top, s->w, view_h);
    zui_fill_rect(s, 0, top, s->w, view_h, l->bg);
    for (int i = 0; i < l->count; i++) {
        const item_t *it = &l->item[i];
        if (it->y + it->h <= scroll || it->y >= scroll + view_h) continue;
        int32_t y = it->y - scroll + top;
        uint32_t fg = it->link && it->link == hover ? C_LINK_HOT : it->fg;
        switch (it->kind) {
            case IT_TEXT: paint_text(s, it, y, fg); break;
            case IT_RECT: zui_fill_rect(s, it->x, y, it->w, it->h, it->fg); break;
            case IT_DOT:  zui_fill_circle(s, it->x + 2, y + 2, 2, it->fg); break;
            case IT_CELL:
                if (it->flags & F_BG) zui_fill_rect(s, it->x, y, it->w, it->h, it->bg);
                zui_draw_rect(s, it->x, y, it->w, it->h, it->fg);
                break;
            case IT_NUMBER:
                snprintf(num, sizeof(num), "%d.", (int)it->len);
                zui_draw_text_over(s, it->x + 20 - zui_text_width(num), y, num, it->fg);
                break;
            case IT_IMAGE:
                if (it->node->img) zui_image_draw_scaled(s, it->x, y, it->w, it->h, it->node->img);
                else {
                    zui_draw_rect(s, it->x, y, it->w, it->h, C_BAR);
                    zui_draw_text_clipped(s, it->x + 8, y + (it->h - CH) / 2, it->w - 8, it->node->alt, fg, 0, 0);
                }
                break;
            default: break;
        }
    }
    zui_reset_clip(s);
}

const dom_node_t *layout_link_at(const layout_t *l, int32_t x, int32_t y) {
    for (int i = 0; i < l->count; i++) {
        const item_t *it = &l->item[i];
        if (it->link && zui_pt_in(x, y, it->x, it->y, it->w, it->h + 2)) return it->link;
    }
    return 0;
}
