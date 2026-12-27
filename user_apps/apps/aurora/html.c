/* =============================================================================
 * ZeruX OS — Aurora: HTML ayrıştırıcı
 * File: user_apps/apps/aurora/html.c
 * =============================================================================
 * Tek geçişli. Açık etiketler bir yığındadır; kapanış etiketi en yakın eşini ve
 * üstündekileri kapatır. Kapatılmamış <p>, <li>, <td>... yenisi gelince kapanır.
 * Girdi güvenilmezdir: her okuma uzunlukla sınırlı, süre uzunlukla orantılıdır.
 */
#include "dom.h"
#include "stdlib.h"
#include "string.h"

#define STACK_MAX 40                  /* yerleşim bu derinlikte özyineler: yığın 32 KB */
#define NODES_MAX 20000
#define DIM_MAX   2000

typedef struct {
    dom_doc_t  *doc;
    const char *s;
    uint32_t    i, len;
    dom_node_t *stack[STACK_MAX];
    int         top;
} parser_t;

static const struct { const char *name; dom_tag_t tag; } TAGS[] = {
    { "html", T_HTML }, { "head", T_HEAD }, { "body", T_BODY }, { "title", T_TITLE }, { "div", T_DIV }, { "span", T_SPAN },
    { "h1", T_H1 }, { "h2", T_H2 }, { "h3", T_H3 }, { "h4", T_H4 }, { "h5", T_H5 }, { "h6", T_H6 },
    { "p", T_P }, { "br", T_BR }, { "wbr", T_VOID }, { "hr", T_HR },
    { "b", T_B }, { "strong", T_B }, { "i", T_I }, { "em", T_I }, { "u", T_U }, { "ins", T_U },
    { "s", T_S }, { "del", T_S }, { "strike", T_S },
    { "code", T_CODE }, { "kbd", T_CODE }, { "samp", T_CODE }, { "tt", T_CODE },
    { "mark", T_MARK }, { "small", T_SMALL }, { "pre", T_PRE }, { "blockquote", T_QUOTE },
    { "a", T_A }, { "img", T_IMG },
    { "ul", T_UL }, { "ol", T_OL }, { "li", T_LI }, { "dl", T_DL }, { "dt", T_DT }, { "dd", T_DD },
    { "table", T_TABLE }, { "thead", T_THEAD }, { "tbody", T_TBODY }, { "tfoot", T_TFOOT }, { "caption", T_CAPTION },
    { "tr", T_TR }, { "th", T_TH }, { "td", T_TD },
    { "header", T_DIV }, { "nav", T_DIV }, { "main", T_DIV }, { "section", T_DIV }, { "article", T_DIV },
    { "aside", T_DIV }, { "footer", T_DIV }, { "form", T_DIV }, { "center", T_DIV }, { "figure", T_DIV },
    { "meta", T_VOID }, { "link", T_VOID }, { "input", T_VOID }, { "source", T_VOID }, { "base", T_VOID },
    { "area", T_VOID }, { "col", T_VOID }, { "embed", T_VOID }, { "param", T_VOID }, { "track", T_VOID },
};

/* Unicode karşılıkları; yazı tipinde olmayanı libzui en yakın harfle çizer */
static const struct { const char *name; uint32_t cp; } ENTITIES[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "deg", 0xB0 }, { "middot", 0xB7 }, { "bull", 0x2022 },
    { "laquo", 0xAB }, { "raquo", 0xBB }, { "ndash", 0x2013 }, { "mdash", 0x2014 }, { "minus", 0x2212 },
    { "hellip", 0x2026 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D },
    { "times", 0xD7 }, { "divide", 0xF7 }, { "plusmn", 0xB1 }, { "sup2", 0xB2 }, { "sup3", 0xB3 },
    { "euro", 0x20AC }, { "pound", 0xA3 }, { "larr", 0x2190 }, { "rarr", 0x2192 },
    { "ccedil", 0xE7 }, { "Ccedil", 0xC7 }, { "ouml", 0xF6 }, { "Ouml", 0xD6 }, { "uuml", 0xFC }, { "Uuml", 0xDC },
};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static int is_ws(char c)    { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

int dom_is_block(dom_tag_t t) {
    return t <= T_BODY || t == T_DIV || (t >= T_H1 && t <= T_P) || t == T_HR || t == T_PRE || t == T_QUOTE ||
           (t >= T_UL && t <= T_TD);
}

/* s[0..n) ile küçük harfli ad aynı mı? */
static int name_is(const char *s, uint32_t n, const char *name) {
    uint32_t k = 0;
    for (; k < n && name[k]; k++) if (tolower((unsigned char)s[k]) != name[k]) return 0;
    return k == n && !name[k];
}

static dom_tag_t tag_of(const char *s, uint32_t n) {
    for (int k = 0; k < COUNT(TAGS); k++) if (name_is(s, n, TAGS[k].name)) return TAGS[k].tag;
    return T_UNKNOWN;
}

/* ── Bellek ─────────────────────────────────────────────────────────────── */

static dom_doc_t *doc_new(const char *s, uint32_t len) {
    dom_doc_t *d = calloc(1, sizeof(*d));
    if (!d) return 0;
    d->cap = 3;                                   /* kök, son metin, düz metin sayfası */
    for (uint32_t i = 0; i < len && d->cap < NODES_MAX; i++) if (s[i] == '<') d->cap += 2;
    d->size = len + 16;                           /* çözülen metin kaynaktan uzun olamaz */
    d->node = calloc((size_t)d->cap, sizeof(dom_node_t));
    d->str = malloc(d->size);
    d->title = "";
    if (!d->node || !d->str) { dom_free(d); return 0; }
    return d;
}

void dom_free(dom_doc_t *d) {
    if (!d) return;
    for (int i = 0; d->node && i < d->count; i++)
        if (d->node[i].img && !d->node[i].img_shared) zui_image_destroy(d->node[i].img);
    free(d->node);
    free(d->str);
    free(d);
}

static dom_node_t *add_node(dom_doc_t *d, dom_node_t *parent, dom_tag_t tag) {
    if (d->count >= d->cap) return 0;
    dom_node_t *n = &d->node[d->count++];
    n->tag = tag;
    n->text = n->attr = n->alt = "";
    if (parent) {
        if (parent->last) parent->last->next = n;
        else parent->first = n;
        parent->last = n;
    }
    return n;
}

static void put(dom_doc_t *d, char c) { if (d->used + 1 < d->size) d->str[d->used++] = c; }
static void put_end(dom_doc_t *d)     { d->str[d->used] = '\0'; if (d->used + 1 < d->size) d->used++; }

static void put_cp(dom_doc_t *d, uint32_t cp) {
    if (cp < 0x80) { put(d, (char)cp); return; }
    if (cp < 0x800) put(d, (char)(0xC0 | (cp >> 6)));
    else {
        if (cp < 0x10000) put(d, (char)(0xE0 | (cp >> 12)));
        else { put(d, (char)(0xF0 | (cp >> 18))); put(d, (char)(0x80 | ((cp >> 12) & 0x3F))); }
        put(d, (char)(0x80 | ((cp >> 6) & 0x3F)));
    }
    put(d, (char)(0x80 | (cp & 0x3F)));
}

/* ── Karakter başvuruları ───────────────────────────────────────────────── */

/* s[0] == '&'. Tüketilen bayt; tanınmıyorsa 0 */
static uint32_t entity(const char *s, uint32_t len, uint32_t *cp) {
    uint32_t i = 1, v = 0;
    if (i < len && s[i] == '#') {
        int hex = ++i < len && (s[i] == 'x' || s[i] == 'X');
        uint32_t start = i += (uint32_t)hex;
        for (; i < len; i++) {
            int c = tolower((unsigned char)s[i]), digit;
            if (is_digit((char)c)) digit = c - '0';
            else if (hex && c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else break;
            if (v <= 0x10FFFF) v = v * (hex ? 16u : 10u) + (uint32_t)digit;    /* taşma yok */
        }
        if (i == start) return 0;
        int bad = (v < 32 && !is_ws((char)v)) || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000);
        *cp = bad ? '?' : v;
        return i < len && s[i] == ';' ? i + 1 : i;
    }
    while (i < len && i < 10 && (is_alpha(s[i]) || is_digit(s[i]))) i++;
    if (i >= len || s[i] != ';') return 0;
    for (int k = 0; k < COUNT(ENTITIES); k++) {
        if ((uint32_t)strlen(ENTITIES[k].name) == i - 1 && !strncmp(ENTITIES[k].name, s + 1, (int)i - 1)) {
            *cp = ENTITIES[k].cp;
            return i + 1;
        }
    }
    return 0;
}

/* ── Öznitelikler ───────────────────────────────────────────────────────── */

/* s[0..n) = etiketin adından sonrası. Değeri v/vn'e yazar: 1 | 0 */
static int find_attr(const char *s, uint32_t n, const char *name, const char **v, uint32_t *vn) {
    uint32_t i = 0;
    while (i < n) {
        while (i < n && (is_ws(s[i]) || s[i] == '/')) i++;
        uint32_t a = i;
        while (i < n && s[i] != '=' && s[i] != '/' && !is_ws(s[i])) i++;
        uint32_t an = i - a;
        while (i < n && is_ws(s[i])) i++;
        if (i >= n || s[i] != '=') continue;       /* değersiz öznitelik */
        i++;
        while (i < n && is_ws(s[i])) i++;
        char q = i < n && (s[i] == '"' || s[i] == '\'') ? s[i++] : 0;
        uint32_t b = i;
        while (i < n && (q ? s[i] != q : !is_ws(s[i]))) i++;
        if (name_is(s + a, an, name)) { *v = s + b; *vn = i - b; return 1; }
        if (q && i < n) i++;
    }
    return 0;
}

static const char *attr_text(dom_doc_t *d, const char *s, uint32_t n, const char *name) {
    const char *v;
    uint32_t vn, cp, used;
    if (!find_attr(s, n, name, &v, &vn)) return "";
    char *out = d->str + d->used;
    for (uint32_t i = 0; i < vn; ) {
        if (v[i] == '&' && (used = entity(v + i, vn - i, &cp))) { put_cp(d, cp); i += used; }
        else put(d, v[i++]);
    }
    put_end(d);
    return out;
}

static int32_t attr_dim(const char *s, uint32_t n, const char *name) {
    const char *v;
    uint32_t vn, i = 0;
    int32_t x = 0;
    if (!find_attr(s, n, name, &v, &vn)) return 0;
    for (; i < vn && i < 6 && is_digit(v[i]); i++) x = x * 10 + (v[i] - '0');
    if (i < vn && v[i] == '%') return 0;
    return x > DIM_MAX ? DIM_MAX : x;
}

/* #rgb, #rrggbb ya da temel renk adı */
static int attr_color(const char *s, uint32_t n, const char *name, uint32_t *out) {
    static const struct { const char *name; uint32_t rgb; } NAMES[] = {
        { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
        { "yellow", 0xFFFF00 }, { "orange", 0xFFA500 }, { "gray", 0x808080 }, { "silver", 0xC0C0C0 }, { "navy", 0x000080 },
    };
    const char *v;
    uint32_t vn, x = 0;
    if (!find_attr(s, n, name, &v, &vn)) return 0;
    for (int k = 0; k < COUNT(NAMES); k++) if (name_is(v, vn, NAMES[k].name)) { *out = NAMES[k].rgb; return 1; }
    if ((vn != 4 && vn != 7) || v[0] != '#') return 0;
    for (uint32_t i = 1; i < vn; i++) {
        int c = tolower((unsigned char)v[i]);
        uint32_t h;
        if (is_digit((char)c)) h = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') h = (uint32_t)(c - 'a' + 10);
        else return 0;
        x = vn == 4 ? (x << 8) | (h * 17) : (x << 4) | h;
    }
    *out = x;
    return 1;
}

/* ── Etiketler ──────────────────────────────────────────────────────────── */

/* Açık a ya da b etiketini kapatır; stop1/stop2'nin dışına çıkmaz */
static void close_open(parser_t *p, dom_tag_t a, dom_tag_t b, dom_tag_t stop1, dom_tag_t stop2) {
    for (int k = p->top; k >= 1; k--) {
        dom_tag_t t = p->stack[k]->tag;
        if (t == a || t == b) { p->top = k - 1; return; }
        if (t == stop1 || t == stop2) return;
    }
}

/* Yeni etiketin kendiliğinden kapattıkları */
static void close_implied(parser_t *p, dom_tag_t tag) {
    if (p->stack[p->top]->tag == T_HEAD && tag != T_TITLE && tag != T_UNKNOWN) p->top--;
    if (tag == T_BODY) close_open(p, T_HEAD, T_HEAD, T_BODY, T_BODY);
    if (dom_is_block(tag)) {
        for (int k = p->top; k >= 1; k--) {
            if (p->stack[k]->tag == T_P) { p->top = k - 1; break; }
            if (dom_is_block(p->stack[k]->tag)) break;
        }
    }
    if (tag == T_LI) close_open(p, T_LI, T_LI, T_UL, T_OL);
    if (tag == T_DT || tag == T_DD) close_open(p, T_DT, T_DD, T_DL, T_DL);
    if (tag == T_TD || tag == T_TH) close_open(p, T_TD, T_TH, T_TR, T_TABLE);
    if (tag == T_TR) close_open(p, T_TR, T_TR, T_TABLE, T_TABLE);
}

static void close_tag(parser_t *p, dom_tag_t tag) {
    int in_table = tag >= T_TABLE && tag <= T_TD;
    for (int k = p->top; k >= 1; k--) {
        dom_tag_t t = p->stack[k]->tag;
        if (t == tag) { p->top = k - 1; return; }
        if ((t == T_TD || t == T_TH) && !in_table) return;     /* hücredeki fazladan </div> tabloyu kapatmasın */
    }
}

static uint32_t find_from(const parser_t *p, uint32_t i, const char *what) {
    uint32_t n = (uint32_t)strlen(what);
    for (; i + n <= p->len; i++) {
        uint32_t k = 0;
        while (k < n && tolower((unsigned char)p->s[i + k]) == what[k]) k++;
        if (k == n) return i;
    }
    return p->len;
}

static void skip_past(parser_t *p, const char *what) {
    uint32_t at = find_from(p, p->i, what);
    p->i = at < p->len ? at + (uint32_t)strlen(what) : p->len;
}

/* p->i '<' üzerinde ve ardından etiket geliyor */
static void parse_tag(parser_t *p) {
    const char *s = p->s;
    if (s[p->i + 1] == '!' || s[p->i + 1] == '?') {
        int comment = p->i + 3 < p->len && s[p->i + 2] == '-' && s[p->i + 3] == '-';
        p->i += comment ? 4 : 2;
        skip_past(p, comment ? "-->" : ">");
        return;
    }
    int closing = s[p->i + 1] == '/';
    uint32_t a = p->i += closing ? 2 : 1;
    while (p->i < p->len && (is_alpha(s[p->i]) || is_digit(s[p->i]) || s[p->i] == '-' || s[p->i] == ':')) p->i++;
    uint32_t an = p->i - a, rest = p->i;
    dom_tag_t tag = tag_of(s + a, an);
    skip_past(p, ">");
    if (closing) { close_tag(p, tag); return; }

    uint32_t rn = p->i - rest;
    if (rn && s[p->i - 1] == '>') rn--;
    int self_closed = rn && s[rest + rn - 1] == '/';
    const char *raw = name_is(s + a, an, "script") ? "</script" : name_is(s + a, an, "style") ? "</style" : 0;
    if (raw) {
        if (!self_closed) { p->i = find_from(p, p->i, raw); skip_past(p, ">"); }
        return;
    }
    if (tag == T_VOID) return;

    close_implied(p, tag);
    dom_node_t *n = add_node(p->doc, p->stack[p->top], tag);
    if (!n) return;
    if (tag == T_A) n->attr = attr_text(p->doc, s + rest, rn, "href");
    if (tag == T_IMG) {
        n->attr = attr_text(p->doc, s + rest, rn, "src");
        n->alt = attr_text(p->doc, s + rest, rn, "alt");
        n->attr_w = attr_dim(s + rest, rn, "width");
        n->attr_h = attr_dim(s + rest, rn, "height");
    }
    n->has_fg = (uint8_t)attr_color(s + rest, rn, "color", &n->fg);
    n->has_bg = (uint8_t)attr_color(s + rest, rn, "bgcolor", &n->bg);
    if (tag == T_BODY && !p->doc->body) p->doc->body = n;
    /* <div/> HTML'de kapanmış sayılmaz; yalnızca tanınmayan (XML, SVG) etiketlerde geçerlidir */
    if (tag == T_BR || tag == T_HR || tag == T_IMG || (self_closed && tag == T_UNKNOWN)) return;
    if (p->top < STACK_MAX - 1) p->stack[++p->top] = n;
}

static int tag_starts(const parser_t *p) {
    if (p->s[p->i] != '<' || p->i + 1 >= p->len) return 0;
    char c = p->s[p->i + 1];
    return is_alpha(c) || c == '/' || c == '!' || c == '?';
}

static void parse_text(parser_t *p) {
    dom_doc_t *d = p->doc;
    char *out = d->str + d->used;
    int pre = 0, space = 0;
    for (int k = p->top; k >= 1; k--) if (p->stack[k]->tag == T_PRE) pre = 1;
    while (p->i < p->len && !tag_starts(p)) {
        uint32_t cp, used = 0;
        char c = p->s[p->i];
        if (c == '&') used = entity(p->s + p->i, p->len - p->i, &cp);
        if (used) { put_cp(d, cp); space = 0; p->i += used; continue; }
        p->i++;
        if (c == '\0') continue;
        if (!pre && is_ws(c)) {                    /* ardışık boşluklar teke iner */
            if (!space) put(d, ' ');
            space = 1;
            continue;
        }
        put(d, c);
        space = 0;
    }
    if (out == d->str + d->used) return;
    put_end(d);
    dom_node_t *n = add_node(d, p->stack[p->top], T_TEXT);
    if (!n) return;
    n->text = out;
    if (p->stack[p->top]->tag == T_TITLE && !d->title[0]) d->title = out;
}

dom_doc_t *html_parse(const char *html, uint32_t len) {
    static parser_t p;
    p.doc = doc_new(html, len);
    if (!p.doc) return 0;
    p.s = html;
    p.len = len;
    p.i = 0;
    p.top = 0;
    p.stack[0] = add_node(p.doc, 0, T_HTML);
    while (p.i < p.len) {
        if (tag_starts(&p)) parse_tag(&p);
        else parse_text(&p);
    }
    return p.doc;
}

dom_doc_t *html_from_text(const char *text, uint32_t len) {
    dom_doc_t *d = doc_new("", 0);
    if (!d) return 0;
    free(d->str);
    d->size = len + 1;
    d->str = malloc(d->size);
    if (!d->str) { dom_free(d); return 0; }
    for (uint32_t i = 0; i < len; i++) if (text[i]) put(d, text[i]);
    put_end(d);
    dom_node_t *pre = add_node(d, add_node(d, 0, T_HTML), T_PRE);
    add_node(d, pre, T_TEXT)->text = d->str;
    return d;
}
