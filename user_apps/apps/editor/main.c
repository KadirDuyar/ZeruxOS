/* =============================================================================
 * ZeruX OS — Metin Düzenleyici
 * File: user_apps/apps/editor/main.c
 * =============================================================================
 * editor [dosya]   dosya yoksa o adla yeni belge açılır
 * editor test      kendi kendini sınar
 *
 * Ctrl+N yeni, O aç, S kaydet, Shift+S farklı kaydet, Z geri al, Y yinele, X/C/V, A tümü,
 * F bul (F3 sonraki, Shift+F3 önceki), G satıra git; Shift+oklar seçer, Ctrl+oklar sözcük atlar.
 */
#include "choose.h"
#include "doc.h"
#include "files.h"
#include "apptest.h"
#include "errno.h"
#include "lang.h"
#include "stdlib.h"
#include "string.h"
#include "sys/stat.h"

#define BAR_H    40
#define STATUS_H 24
#define GUTTER   48                      /* satır numarası: 5 hane + boşluk */
#define TEXT_X   (GUTTER + 6)
#define ROW_H    18
#define SCROLL_W 14

enum { B_NEW, B_OPEN, B_SAVE, B_SAVEAS, B_UNDO, B_REDO, B_FIND, B_COUNT };
enum { ASK_NONE, ASK_FIND, ASK_GOTO };                               /* alttaki satır */
enum { THEN_NOTHING, THEN_NEW, THEN_OPEN, THEN_CLOSE };              /* kaydetme sorusundan sonra yapılacak */

enum { WARN_NONE, WARN_DIRTY, WARN_OVER };                            /* kaydedilsin mi / üzerine yazılsın mı */

static zui_window_t  g_win;
static zui_button_t  g_btn[B_COUNT], g_yes, g_no, g_cancel;
static zui_textbox_t g_input;
static int           g_ask, g_warn, g_then, g_quit;                  /* warn: açık soru (WARN_*) */
static int           g_top, g_left, g_drag;                          /* ilk görünen satır ve sütun */
static char          g_path[ZX_PATH_MAX], g_find[128], g_msg[200], g_clip_path[ZX_PATH_MAX], g_over[ZX_PATH_MAX];

/* ── Görünüm ────────────────────────────────────────────────────────────── */

static int32_t text_h(void) { return g_win.surf.h - BAR_H - STATUS_H; }
static int rows(void) { int n = text_h() / ROW_H; return n < 1 ? 1 : n; }
static int cols(void) { int n = (g_win.surf.w - TEXT_X - SCROLL_W) / 8; return n < 1 ? 1 : n; }

static void clamp_top(void) {
    int max = doc_lines() - rows();
    if (g_top > max) g_top = max;
    if (g_top < 0) g_top = 0;
}

static void show_cursor(void) {
    int line = doc_line_of(doc_cur()), col = doc_col(doc_cur());
    if (line < g_top) g_top = line;
    if (line >= g_top + rows()) g_top = line - rows() + 1;
    if (col < g_left) g_left = col > 8 ? col - 8 : 0;
    if (col >= g_left + cols()) g_left = col - cols() + 9;
    clamp_top();
}

static void draw_line(zui_surface_t *s, int line, int32_t y, int from, int to) {
    const zui_theme_t *t = zui_theme_get();
    const char *text = doc_text();
    int col = 0, end = doc_line_end(line), right = g_left + cols();
    for (int p = doc_line(line); p <= end && col < right; ) {
        const char *q = text + p;
        uint32_t cp = p < end ? zui_utf8_next(&q) : ' ';
        int wide = cp == '\t' ? DOC_TAB - col % DOC_TAB : 1;
        int32_t x = TEXT_X + (col - g_left) * 8;
        if (p >= from && p < to) {                                   /* satır sonu da seçili görünsün */
            int32_t x0 = x < TEXT_X ? TEXT_X : x;
            zui_fill_rect(s, x0, y, x + wide * 8 - x0, ROW_H, t->title_top);
        }
        if (col >= g_left && cp > ' ') zui_draw_glyph(s, x, y + 1, cp, t->text, 0, 0);
        col += wide;
        p = p < end ? (int)(q - text) : end + 1;
    }
}

static void draw_warn(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    int32_t w = 400, h = 124, x = (s->w - w) / 2, y = (s->h - h) / 2;
    zui_draw_panel(s, x, y, w, h, 1);
    zui_draw_text_over(s, x + 16, y + 14, g_warn == WARN_OVER ? tr("This file already exists. Overwrite it?") : tr("Save the changes?"), t->accent_hi);
    zui_draw_text_clipped(s, x + 16, y + 42, w - 32, g_warn == WARN_OVER ? path_name(g_over) : g_path[0] ? path_name(g_path) : tr("Untitled document"), t->text, 0, 0);
    g_yes.x = x + 16; g_no.x = x + 124; g_cancel.x = x + w - 104;
    g_yes.y = g_no.y = g_cancel.y = y + h - 42;
    zui_button_draw(s, &g_yes);
    if (g_warn == WARN_DIRTY) zui_button_draw(s, &g_no);
    zui_button_draw(s, &g_cancel);
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    char line[320];
    int from, to, cur = doc_cur(), cl = doc_line_of(cur), cc = doc_col(cur);
    doc_sel(&from, &to);
    zui_clear(s, t->bg_deep);

    zui_set_clip(s, 0, BAR_H, s->w, text_h());
    zui_fill_rect(s, 0, BAR_H, GUTTER, text_h(), t->bg);
    for (int i = 0; i <= rows() && g_top + i < doc_lines(); i++) {
        int32_t y = BAR_H + i * ROW_H;
        int here = g_top + i == cl;
        if (here && from == to) zui_fill_rect(s, GUTTER, y, s->w - GUTTER, ROW_H, t->bg);
        snprintf(line, sizeof(line), "%5d", g_top + i + 1);
        zui_draw_text_over(s, 2, y + 1, line, here ? t->accent_hi : t->text_dim);
        draw_line(s, g_top + i, y, from, to);
    }
    if (cc >= g_left && cl >= g_top) zui_fill_rect(s, TEXT_X + (cc - g_left) * 8, BAR_H + (cl - g_top) * ROW_H + 1, 2, ROW_H - 2, t->accent_hi);
    zui_reset_clip(s);
    zui_draw_scrollbar(s, s->w - SCROLL_W + 1, BAR_H, text_h(), doc_lines(), rows(), g_top);

    zui_fill_rect(s, 0, 0, s->w, BAR_H, t->panel);
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);

    int32_t y = s->h - STATUS_H;
    zui_fill_rect(s, 0, y, s->w, STATUS_H, t->panel);
    zui_fill_rect(s, 0, y, s->w, 1, t->border);
    if (g_ask) {
        const char *label = g_ask == ASK_FIND ? tr("Find:") : tr("Line:");
        zui_draw_text_over(s, 8, y + 4, label, t->accent_hi);
        g_input.x = 64; g_input.y = y + 1; g_input.w = 300; g_input.h = STATUS_H - 2;
        zui_textbox_draw(s, &g_input);
        zui_draw_text_clipped(s, 376, y + 4, s->w - 384, g_msg[0] ? g_msg : tr("Enter: go   Esc: close"), t->text_dim, 0, 0);
    } else {
        snprintf(line, sizeof(line), tr("Line %d, column %d   Lines: %d%s"), cl + 1, cc + 1, doc_lines(), doc_crlf() ? "   CRLF" : "");
        int32_t w = zui_text_width(line) + 12;
        zui_draw_text_over(s, s->w - w, y + 4, line, t->text_dim);
        zui_draw_text_clipped(s, 8, y + 4, s->w - w - 16, g_msg[0] ? g_msg : g_path[0] ? g_path : tr("Untitled document"), g_msg[0] ? t->warn : t->text_dim, 0, 0);
    }
    if (choose_active()) choose_draw(s);
    if (g_warn) draw_warn(s);
    zui_win_present(&g_win);
}

static void update_title(void) {
    static char last[ZX_WIN_TITLE_MAX];
    char title[ZX_NAME_MAX + 40], cut[ZX_WIN_TITLE_MAX];
    snprintf(title, sizeof(title), "%s%s", doc_dirty() ? "* " : "", g_path[0] ? path_name(g_path) : tr("Untitled"));
    int n = 0;                                                       /* harfi ortasından bölmeden kısalt */
    for (const char *p = title; *p; ) {
        const char *q = p;
        zui_utf8_next(&q);
        if (q - title >= ZX_WIN_TITLE_MAX) break;
        n = (int)(q - title);
        p = q;
    }
    memcpy(cut, title, (size_t)n);
    cut[n] = '\0';
    if (!strcmp(cut, last)) return;
    strcpy(last, cut);
    zwin_set_title(g_win.id, cut);
}

/* ── Dosya ──────────────────────────────────────────────────────────────── */

static void fail(const char *what, int r) {
    if (r == DOC_BINARY)   snprintf(g_msg, sizeof(g_msg), tr("%s: not a text file."), what);
    else if (r == DOC_BIG) snprintf(g_msg, sizeof(g_msg), tr("%s: too large (1 MB at most)."), what);
    else if (errno == EPERM) snprintf(g_msg, sizeof(g_msg), tr("%s: no permission to change this file."), what);
    else                   snprintf(g_msg, sizeof(g_msg), "%s: %s", what, strerror(errno));
}

static void load(const char *path) {
    struct stat st;
    char p[ZX_PATH_MAX];
    strcpy(p, path);
    int r = doc_load(p);
    if (r == DOC_ERR && errno == ENOENT && stat(p, &st) < 0) {       /* editor yeni.txt */
        r = doc_new();
        if (r == DOC_OK) snprintf(g_msg, sizeof(g_msg), tr("New file: created when you save."));
    } else if (r == DOC_OK) g_msg[0] = '\0';
    if (r != DOC_OK) { fail(path_name(p), r); return; }
    strcpy(g_path, p);
    g_top = g_left = 0;
}

static void start_dir(char *out) {
    if (g_path[0]) strcpy(out, g_path);
    else path_home("desktop", out);
}

static void then(int what) {
    char dir[ZX_PATH_MAX];
    g_then = THEN_NOTHING;
    if (what == THEN_CLOSE) g_quit = 1;
    if (what == THEN_NEW && doc_new() == DOC_OK) { g_path[0] = g_msg[0] = '\0'; g_top = g_left = 0; }
    if (what == THEN_OPEN) { start_dir(dir); choose_open(0, dir); }
}

static int save_to(const char *path) {
    int r = doc_save(path);
    if (r != DOC_OK) { fail(path_name(path), r); g_then = THEN_NOTHING; return 0; }
    if (path != g_path) strcpy(g_path, path);
    snprintf(g_msg, sizeof(g_msg), tr("Saved."));
    then(g_then);
    return 1;
}

static void save(int as) {
    char p[ZX_PATH_MAX];
    if (g_path[0] && !as) { save_to(g_path); return; }
    if (g_path[0]) strcpy(p, g_path);
    else {
        path_home("desktop", p);
        char dir[ZX_PATH_MAX];
        strcpy(dir, p);
        if (files_free_name(dir, "yeni.txt", p) < 0) strcpy(p, dir);
    }
    choose_open(1, p);
}

static void warn(int what) {
    g_warn = what;
    g_yes.state = g_no.state = g_cancel.state = ZUI_STATE_NORMAL;
}

/* Kaydedilmemiş değişiklik varsa önce sorar */
static void guard(int what) {
    if (!doc_dirty()) { then(what); return; }
    g_then = what;
    warn(WARN_DIRTY);
}

/* "Farklı kaydet"te seçilen yol: başka bir dosyanın üzerine sormadan yazılmaz */
static void save_as(const char *path) {
    struct stat st;
    if (!strcmp(path, g_path) || stat(path, &st) < 0) { save_to(path); return; }
    strcpy(g_over, path);
    warn(WARN_OVER);
}

/* ── Pano: bütün düzenleyici pencereleri ortak kullanır ─────────────────── */

static int clip_copy(void) {
    int from, to;
    if (!g_clip_path[0] || !doc_sel(&from, &to)) return 0;
    int fd = creat(g_clip_path);
    int ok = fd >= 0 && write(fd, doc_text() + from, to - from) == to - from;
    if (fd >= 0) close(fd);
    if (!ok) fail(tr("Clipboard"), DOC_ERR);
    return ok;
}

static void clip_paste(void) {
    struct stat st;
    int fd = stat(g_clip_path, &st) < 0 || !st.st_size || st.st_size > DOC_MAX ? -1 : open(g_clip_path, O_RDONLY), n = 0, r;
    if (fd < 0) return;
    char *buf = malloc(st.st_size);
    while (buf && n < (int)st.st_size && (r = read(fd, buf + n, (int)st.st_size - n)) > 0) n += r;
    close(fd);
    if (!buf || (n && doc_insert(buf, n) < 0)) strcpy(g_msg, tr("Cannot paste: the document or memory is full."));
    free(buf);
}

/* ── Komutlar ───────────────────────────────────────────────────────────── */

static void ask(int what) {
    int from, to;
    char pick[sizeof(g_find)] = "";
    g_ask = what;
    g_msg[0] = '\0';
    if (what == ASK_FIND) {
        strcpy(pick, g_find);
        if (doc_sel(&from, &to) && to - from < (int)sizeof(pick) &&
            doc_line_of(from) == doc_line_of(to)) {
            memcpy(pick, doc_text() + from, (size_t)(to - from));
            pick[to - from] = '\0';
        }
    }
    zui_textbox_set(&g_input, pick);
    g_input.state = ZUI_STATE_FOCUSED;
}

static void find(int dir) {
    int from, to;
    if (!g_find[0]) { ask(ASK_FIND); return; }
    doc_sel(&from, &to);
    int at = doc_find(g_find, dir > 0 ? to : from - 1, dir);
    if (at < 0) { snprintf(g_msg, sizeof(g_msg), tr("Not found: %s"), g_find); return; }
    g_msg[0] = '\0';
    doc_move(at, 0);
    doc_move(at + strlen(g_find), 1);
}

static void command(int id) {
    int ok = 1;
    switch (id) {
        case B_NEW:    guard(THEN_NEW); break;
        case B_OPEN:   guard(THEN_OPEN); break;
        case B_SAVE:   save(0); break;
        case B_SAVEAS: save(1); break;
        case B_UNDO:   ok = doc_undo(); break;
        case B_REDO:   ok = doc_redo(); break;
        case B_FIND:   ask(ASK_FIND); break;
        default: break;
    }
    if (!ok) strcpy(g_msg, id == B_UNDO ? tr("Nothing to undo.") : tr("Nothing to redo."));
    show_cursor();
}

/* Enter: yeni satır bir öncekinin girintisiyle başlar */
static int new_line(void) {
    char s[66] = "\n";
    int from, to, n = 1;
    doc_sel(&from, &to);
    for (int p = doc_line(doc_line_of(from)); p < from && n < 65 && (doc_text()[p] == ' ' || doc_text()[p] == '\t'); p++) s[n++] = doc_text()[p];
    return doc_insert(s, n);
}

static int type_char(uint32_t cp) {
    char s[3];
    if (cp < 32 || cp == 127 || cp > 0x7FF) return 0;
    if (cp < 0x80) { s[0] = (char)cp; return doc_insert(s, 1); }
    s[0] = (char)(0xC0 | (cp >> 6));
    s[1] = (char)(0x80 | (cp & 0x3F));
    return doc_insert(s, 2);
}

static int key(const struct zx_event *ev) {
    int shift = (ev->mods & ZX_MOD_SHIFT) != 0, ctrl = (ev->mods & ZX_MOD_CTRL) != 0, r = 0;
    int cur = doc_cur(), line = doc_line_of(cur), from, to;
    switch (ev->a) {
        case ZX_KEY_LEFT:
            if (!shift && !ctrl && doc_sel(&from, &to)) doc_move(from, 0);
            else doc_move(ctrl ? doc_word(cur, -1) : doc_prev(cur), shift);
            break;
        case ZX_KEY_RIGHT:
            if (!shift && !ctrl && doc_sel(&from, &to)) doc_move(to, 0);
            else doc_move(ctrl ? doc_word(cur, 1) : doc_next(cur), shift);
            break;
        case ZX_KEY_UP:        doc_vmove(-1, shift); break;
        case ZX_KEY_DOWN:      doc_vmove(1, shift); break;
        case ZX_KEY_PGUP:      g_top -= rows() - 1; doc_vmove(1 - rows(), shift); break;
        case ZX_KEY_PGDN:      g_top += rows() - 1; doc_vmove(rows() - 1, shift); break;
        case ZX_KEY_HOME:      doc_move(ctrl ? 0 : doc_line(line), shift); break;
        case ZX_KEY_END:       doc_move(ctrl ? doc_len() : doc_line_end(line), shift); break;
        case ZX_KEY_BACKSPACE: r = doc_erase(-1); break;
        case ZX_KEY_DELETE:    r = doc_erase(1); break;
        case ZX_KEY_ENTER:     r = new_line(); break;
        case ZX_KEY_TAB:       r = doc_insert("\t", 1); break;
        case ZX_KEY_F3:        find(shift ? -1 : 1); break;
        case ZX_KEY_ESC:       g_msg[0] = '\0'; return 1;
        default:
            if (ctrl) {
                switch (tolower(ev->a)) {
                    case 'n': command(B_NEW); break;
                    case 'o': command(B_OPEN); break;
                    case 's': command(shift ? B_SAVEAS : B_SAVE); break;
                    case 'z': command(B_UNDO); break;
                    case 'y': command(B_REDO); break;
                    case 'f': command(B_FIND); break;
                    case 'g': ask(ASK_GOTO); break;
                    case 'a': doc_move(0, 0); doc_move(doc_len(), 1); return 1;      /* görünüm yerinde kalsın */
                    case 'c': clip_copy(); return 1;
                    case 'x': if (clip_copy()) r = doc_erase(-1); break;
                    case 'v': clip_paste(); break;
                    default: return 0;
                }
                break;
            }
            if (ev->b < 32) return 0;
            r = type_char((uint32_t)ev->b);
    }
    if (r < 0) strcpy(g_msg, tr("Cannot change: the document or memory is full."));
    show_cursor();
    return 1;
}

static int ask_event(const struct zx_event *ev) {
    if (ev->a == ZX_KEY_ESC) { g_ask = ASK_NONE; g_msg[0] = '\0'; return 1; }
    if (ev->a == ZX_KEY_ENTER || ev->a == ZX_KEY_F3) {
        if (g_ask == ASK_GOTO) {
            int n = atoi(g_input.text);
            g_ask = ASK_NONE;
            if (n > 0) { doc_move(doc_line(n > doc_lines() ? doc_lines() - 1 : n - 1), 0); show_cursor(); }
            return 1;
        }
        strncpy(g_find, g_input.text, sizeof(g_find));
        if (g_find[0]) find(ev->mods & ZX_MOD_SHIFT ? -1 : 1);
        show_cursor();
        return 1;
    }
    return zui_textbox_event(&g_input, ev) != 0;
}

static int warn_event(const struct zx_event *ev) {
    int y = 0, n = 0, c = 0, what = g_warn;
    if (ev->type == ZX_EV_KEY_DOWN) { y = ev->a == ZX_KEY_ENTER; c = ev->a == ZX_KEY_ESC; }
    else {
        y = zui_button_event(&g_yes, ev);
        if (what == WARN_DIRTY) n = zui_button_event(&g_no, ev);
        c = zui_button_event(&g_cancel, ev);
    }
    if (y == 1 || n == 1 || c == 1) g_warn = WARN_NONE;
    if (y == 1) { if (what == WARN_OVER) save_to(g_over); else save(0); }
    if (n == 1) then(g_then);
    if (c == 1) g_then = THEN_NOTHING;
    return y || n || c;
}

/* ── Fare ───────────────────────────────────────────────────────────────── */

static int at_mouse(int32_t x, int32_t y) {
    int row = y < BAR_H ? -1 : (y - BAR_H) / ROW_H;
    int col = g_left + (x < TEXT_X ? 0 : (x - TEXT_X + 4) / 8);
    return doc_at(g_top + row, col);
}

static int mouse(const struct zx_event *ev) {
    static int last_ms, last_pos = -1;
    if (ev->type == ZX_EV_MOUSE_WHEEL) { g_top -= ev->a * 3; clamp_top(); return 1; }
    if (ev->type == ZX_EV_MOUSE_UP)    { g_drag = 0; return 0; }
    int down = ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT;
    int inside = ev->y >= BAR_H && ev->y < BAR_H + text_h();
    if ((down && inside && ev->x >= g_win.surf.w - SCROLL_W) || (g_drag == 2 && ev->type == ZX_EV_MOUSE_MOVE)) {
        g_drag = 2;
        g_top = (ev->y - BAR_H) * doc_lines() / text_h() - rows() / 2;
        clamp_top();
        return 1;
    }
    if (down && inside) {
        int pos = at_mouse(ev->x, ev->y), now = uptime_ms();
        if (pos == last_pos && now - last_ms < 450) {                /* çift tık: sözcük */
            int a = pos, b = pos, line = doc_line_of(pos);
            a = doc_word(doc_next(pos), -1);
            b = doc_word(a, 1);
            while (b > a && (doc_text()[b - 1] == ' ' || doc_text()[b - 1] == '\n' || doc_text()[b - 1] == '\t')) b--;
            if (a < doc_line(line)) a = doc_line(line);
            doc_move(a, 0);
            doc_move(b, 1);
            last_pos = -1;
            return 1;
        }
        last_pos = pos;
        last_ms = now;
        doc_move(pos, (ev->mods & ZX_MOD_SHIFT) != 0);
        g_drag = 1;
        g_msg[0] = '\0';
        return 1;
    }
    if (g_drag == 1 && ev->type == ZX_EV_MOUSE_MOVE) { doc_move(at_mouse(ev->x, ev->y), 1); show_cursor(); return 1; }
    int dirty = 0;
    for (int i = 0; i < B_COUNT; i++) {
        int r = zui_button_event(&g_btn[i], ev);
        if (r == 1) { command(i); return 1; }
        dirty |= r;
    }
    return dirty != 0;
}

static int on_event(const struct zx_event *ev) {
    char p[ZX_PATH_MAX];
    if (ev->type == ZX_EV_RESIZE) { zui_win_remap(&g_win); clamp_top(); return 1; }
    if (ev->type == ZX_EV_CLOSE)  { if (!g_warn) guard(THEN_CLOSE); return 1; }
    int is_mouse = ev->type == ZX_EV_MOUSE_DOWN || ev->type == ZX_EV_MOUSE_UP || ev->type == ZX_EV_MOUSE_MOVE || ev->type == ZX_EV_MOUSE_WHEEL;
    if (!is_mouse && ev->type != ZX_EV_KEY_DOWN) return 0;
    if (g_warn) return warn_event(ev);
    if (choose_active()) {
        int r = choose_event(ev, p);
        if (r == 2) { if (choose_saving()) save_as(p); else load(p); }
        else if (!choose_active()) g_then = THEN_NOTHING;
        return r != 0;
    }
    if (is_mouse) return mouse(ev);
    return g_ask ? ask_event(ev) : key(ev);
}

/* ── Kendi kendini sınama ───────────────────────────────────────────────── */

static int is(const char *want) { return !strcmp(doc_text(), want) && doc_len() == strlen(want); }

static int file_is(const char *path, const char *want, int n) {
    static char buf[64];
    int fd = open(path, O_RDONLY), r = fd < 0 ? -1 : read(fd, buf, sizeof(buf));
    if (fd >= 0) close(fd);
    return r == n && !memcmp(buf, want, (size_t)n);
}

static int put_file(const char *path, const char *data, int n) {
    int fd = creat(path), ok = fd >= 0 && write(fd, data, n) == n;
    if (fd >= 0) close(fd);
    return ok;
}

static void type(const char *s) { while (*s) type_char(zui_utf8_next(&s)); }

static int self_test(void) {
    char dir[ZX_PATH_MAX], f[ZX_PATH_MAX], tmp[ZX_PATH_MAX];
    int from, to;
    struct stat st;
    if (sec_data_dir(dir, sizeof(dir)) < 0 || path_join(dir, "deneme.txt", f) < 0) { app_check(0, "editor: veri klasoru"); return 1; }
    strcpy(tmp, f);
    strcat(tmp, "~");
    unlink(f);
    unlink(tmp);

    /* Yazma, Türkçe harf, silme */
    doc_new();
    type("Güneş ışığı");      /* lang-ok */
    int typed = is("Güneş ışığı") && doc_col(doc_len()) == 11 && doc_dirty();      /* lang-ok */
    doc_erase(-1); doc_erase(-1);
    doc_move(0, 0);
    doc_erase(1);
    app_check(typed && is("üneş ışı"), "editor: Turkce harfler tek harf sayilir, silme harfi bolmez");

    /* Geri al / yinele: harf harf yazılan sözcük tek adım */
    doc_new();
    type("bir iki");
    doc_insert("\nson", 4);
    int u = doc_undo() && is("bir iki") && doc_undo() && is("bir ") && doc_undo() && is("") && !doc_undo() && !doc_dirty();
    int r = doc_redo() && doc_redo() && doc_redo() && is("bir iki\nson") && !doc_redo();
    doc_undo();
    type("X");
    app_check(u && r && is("bir ikiX") && !doc_redo(), "editor: geri al ve yinele");

    /* Yüzlerce rastgele değişiklik: hepsi geri alınınca başlangıç, hepsi yinelenince son hali */
    doc_new();
    static char end[4096];
    uint32_t rnd = 12345;
    int n = 0, ok = 1;
    for (; n < 400; n++) {
        rnd = rnd * 1103515245u + 12345u;
        int at = (int)((rnd >> 8) % (uint32_t)(doc_len() + 1));
        doc_move(at, 0);
        if ((rnd >> 4) % 3 == 0) { doc_move(at + 5, 1); doc_erase(1); }
        else doc_insert((rnd & 64) ? "abc\ndef" : "xy z", (rnd & 64) ? 7 : 4);
        ok &= doc_line(doc_lines()) == doc_len();
    }
    strcpy(end, doc_len() < (int)sizeof(end) ? doc_text() : "?");
    int undone = 0, redone = 0;
    while (doc_undo()) undone++;
    ok &= is("") && undone > 100;
    while (doc_redo()) redone++;
    app_check(ok && redone == undone && is(end), "editor: 400 rastgele degisiklik eksiksiz geri alinip yineleniyor");

    /* İmleç: sütun hatırlama, sekme, sözcük, satır */
    doc_new();
    doc_insert("uzun bir satir\nk\n\tson_soz x", 27);
    doc_move(10, 0);
    doc_vmove(1, 0);
    int short_line = doc_cur() == 16;
    doc_vmove(-1, 0);
    app_check(doc_lines() == 3 && short_line && doc_cur() == 10 && doc_col(18) == 4 && doc_at(2, 4) == 18 && doc_at(2, 1) == 17 &&
              doc_word(0, 1) == 5 && doc_word(27, -1) == 26 && doc_word(18, 1) == 26 && doc_line_of(16) == 1,
              "editor: imlec sutunu, sekme ve sozcuk atlama");
    doc_move(5, 0);
    doc_move(8, 1);
    int sel = doc_sel(&from, &to) && from == 5 && to == 8;
    type("B");
    app_check(sel && !strncmp(doc_text(), "uzun B satir", 12), "editor: secimin yerine yazilir");

    /* Bul */
    app_check(doc_find("SATIR", 0, 1) == 7 && doc_find("uzun", 5, 1) == 0 && doc_find("uzun", 3, -1) == 0 &&
              doc_find("yok", 0, 1) == -1 && doc_find("", 0, 1) == -1, "editor: bul basa sarar, harf buyuklugune bakmaz");

    /* Kaydet, yeniden aç; satır sonu ve BOM korunur */
    int sv = doc_save(f) == DOC_OK && !doc_dirty() && stat(tmp, &st) < 0;
    strcpy(end, doc_text());
    type("!");
    sv = sv && doc_dirty() && doc_undo() && !doc_dirty() && doc_save(f) == DOC_OK && doc_load(f) == DOC_OK && is(end);
    app_check(sv, "editor: kaydedilen dosya ayni aciliyor, gecici dosya kalmiyor");
    int crlf = put_file(f, "\xEF\xBB\xBF" "a\r\nb\r\n", 9) && doc_load(f) == DOC_OK && doc_crlf() && is("a\nb\n");
    type("c");
    crlf = crlf && doc_save(f) == DOC_OK && file_is(f, "\xEF\xBB\xBF" "ca\r\nb\r\n", 10);
    int mixed = put_file(f, "a\r\nb\n", 5) && doc_load(f) == DOC_OK && !doc_crlf() && doc_save(f) == DOC_OK && file_is(f, "a\r\nb\n", 5);
    app_check(crlf && mixed, "editor: Windows satir sonu ve BOM korunuyor");

    /* Reddedilenler: açık belge değişmez */
    doc_new();
    type("dur");
    int bad = put_file(f, "a\0b", 3) && doc_load(f) == DOC_BINARY && doc_load("/disk/fat0/bin") == DOC_ERR &&
              doc_load("/disk/fat0/yok.txt") == DOC_ERR && doc_load("/wire/null") == DOC_ERR;
    app_check(bad && is("dur") && doc_dirty(), "editor: ikili dosya, klasor ve aygit reddedilir, belge korunur");
    int no = doc_save("/disk/fat0/bin/hello.elf") == DOC_ERR && errno == EPERM && doc_save("/disk/fat0/bin") == DOC_ERR;
    app_check(no && doc_dirty() && stat("/disk/fat0/bin/hello.elf", &st) == 0 && st.st_size > 1000, "editor: yetkisiz kayit dosyayi bozmaz");
    int inv = put_file(f, "\xFF\xC3\nx", 4) && doc_load(f) == DOC_OK && doc_lines() == 2 && doc_prev(2) == 1 && doc_save(f) == DOC_OK &&
              file_is(f, "\xFF\xC3\nx", 4);
    app_check(inv, "editor: bozuk UTF-8 aynen korunuyor");

    /* Büyük dosya: 1 MB açılır ve düzenlenir, üstü reddedilir */
    char *big = malloc(DOC_MAX + 1);
    int bigok = 0;
    if (big) {
        for (int i = 0; i <= DOC_MAX; i++) big[i] = i % 40 == 39 ? '\n' : 'a';
        bigok = put_file(f, big, DOC_MAX) && doc_load(f) == DOC_OK && doc_lines() == DOC_MAX / 40 + 1;
        doc_move(DOC_MAX / 2, 0);
        bigok = bigok && doc_insert("x", 1) < 0 && doc_len() == DOC_MAX && doc_erase(1) == 0 && doc_insert("y", 1) == 0 && doc_undo() && doc_undo();
        bigok = bigok && !memcmp(doc_text(), big, DOC_MAX);
        int fd = open(f, O_WRONLY | O_APPEND);
        bigok = bigok && fd >= 0 && write(fd, "z", 1) == 1;
        if (fd >= 0) close(fd);
        bigok = bigok && doc_load(f) == DOC_BIG;
    }
    free(big);
    app_check(bigok, "editor: 1 MB dosya acilir, buyugu reddedilir");

    /* Girinti ve pano */
    doc_new();
    doc_insert("\t  if", 5);
    new_line();
    app_check(is("\t  if\n\t  "), "editor: yeni satir girintiyi surdurur");
    path_join(dir, "pano-test.txt", g_clip_path);
    doc_move(0, 0);
    doc_move(5, 1);
    int cp = clip_copy();
    doc_move(doc_len(), 0);
    clip_paste();
    app_check(cp && is("\t  if\n\t  \t  if"), "editor: kopyala ve yapistir");
    app_check(files_app("a.txt") && files_app("a.txt") == files_app("LOG.CFG") && stat(files_app("a.txt"), &st) == 0, "editor: metin dosyalari duzenleyiciyle acilir");
    unlink(g_clip_path);
    unlink(f);
    return g_apptest_fail != 0;
}

/* ── Başlangıç ──────────────────────────────────────────────────────────── */

int main(int argc, char **argv) {
    static const char *const LABEL[B_COUNT] = { TR_N("New"), TR_N("Open"), TR_N("Save"), TR_N("Save as"), TR_N("Undo"), TR_N("Redo"), TR_N("Find") };
    int32_t x = 8;
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    for (int i = 0; i < B_COUNT; i++) {
        int32_t w = zui_text_width(tr(LABEL[i])) + 20;
        zui_button_init(&g_btn[i], i, x, 6, w, 28, tr(LABEL[i]), 0);
        x += w + 6;
    }
    zui_textbox_init(&g_input, 0, 0, 100, 22, "");
    zui_button_init(&g_yes, 0, 0, 0, 100, 28, tr("Save"), 1);
    zui_button_init(&g_no, 0, 0, 0, 100, 28, tr("Don't save"), 0);
    zui_button_init(&g_cancel, 0, 0, 0, 88, 28, tr("Cancel"), 0);
    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (sec_data_dir(g_clip_path, sizeof(g_clip_path) - 16) == 0) strcat(g_clip_path, "/pano.txt");
    else g_clip_path[0] = '\0';

    if (doc_new() != DOC_OK || zui_win_open(&g_win, tr("Untitled"), ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 720, 460, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("editor: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 560, 380);
    if (argc > 1) {
        char cwd[ZX_PATH_MAX], p[ZX_PATH_MAX];
        if (argv[1][0] == '/' && strlen(argv[1]) < ZX_PATH_MAX) load(argv[1]);
        else if (getcwd(cwd, sizeof(cwd)) && path_join(cwd, argv[1], p) == 0) load(p);
        else snprintf(g_msg, sizeof(g_msg), tr("The path is too long."));
    }
    update_title();
    draw();

    while (!g_quit) {
        struct zx_event ev;
        int r = zui_win_poll(&g_win, &ev, 1000), dirty = 0;
        if (r < 0) return 1;
        for (; r == 1 && !g_quit; r = zui_win_poll(&g_win, &ev, 0)) dirty |= on_event(&ev);      /* biriken olaylar tek çizimde */
        if (dirty && !g_quit) { update_title(); draw(); }
    }
    zui_win_close(&g_win);
    return 0;
}
