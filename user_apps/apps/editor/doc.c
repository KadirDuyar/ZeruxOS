/* =============================================================================
 * ZeruX OS — Metin Düzenleyici: belge
 * File: user_apps/apps/editor/doc.c
 * =============================================================================
 */
#include "doc.h"
#include "stdlib.h"
#include "string.h"
#include "sys/stat.h"
#include "zui.h"

#define UNDO_MAX   512
#define UNDO_BYTES (2 * DOC_MAX)

/* pos'taki del bayt silinip yerine ins bayt kondu. data: önce silinen, sonra eklenen */
typedef struct { int pos, del, ins, cur, anchor; char *data; } step_t;

static char  *g_text;
static int    g_len, g_cap;
static int   *g_line, g_lines, g_line_cap;
static int    g_cur, g_anchor, g_goal = -1;
static int    g_crlf, g_bom;
static step_t g_step[UNDO_MAX];
static int    g_steps, g_done, g_saved, g_bytes;        /* done: geri alınmamış adımlar; saved: diskteki durum, -1 = ulaşılamaz */

const char *doc_text(void)  { return g_text; }
int         doc_len(void)   { return g_len; }
int         doc_lines(void) { return g_lines; }
int         doc_cur(void)   { return g_cur; }
int         doc_dirty(void) { return g_done != g_saved; }
int         doc_crlf(void)  { return g_crlf; }

/* ── Satırlar ve konumlar ───────────────────────────────────────────────── */

static void index_lines(void) {
    g_line[0] = 0;
    g_lines = 1;
    for (int i = 0; i < g_len; i++) if (g_text[i] == '\n') g_line[g_lines++] = i + 1;
}

/* lines satırlık yer ayırır; değişiklikten önce çağrılır ki yarıda kalmasın */
static int reserve_lines(int lines) {
    if (lines <= g_line_cap) return 0;
    int cap = lines + lines / 2 + 64;
    int *p = realloc(g_line, (size_t)cap * sizeof(int));
    if (!p) return -1;
    g_line = p;
    g_line_cap = cap;
    return 0;
}

static int newlines(const char *s, int n) {
    int c = 0;
    for (int i = 0; i < n; i++) c += s[i] == '\n';
    return c;
}

int doc_line(int i)     { return i < 0 ? 0 : i >= g_lines ? g_len : g_line[i]; }
int doc_line_end(int i) { return i >= g_lines - 1 ? g_len : g_line[i + 1] - 1; }

int doc_line_of(int pos) {
    int lo = 0, hi = g_lines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (g_line[mid] <= pos) lo = mid; else hi = mid - 1;
    }
    return lo;
}

int doc_next(int pos) {
    const char *p = g_text + pos;
    if (pos >= g_len) return g_len;
    zui_utf8_next(&p);
    return (int)(p - g_text);
}

/* Bozuk UTF-8'de de ekrandaki harflerle aynı bölünsün diye satır başından yürünür */
int doc_prev(int pos) {
    if (pos <= 0) return 0;
    int at = doc_line(doc_line_of(pos)), last = at;
    if (at == pos) return pos - 1;
    while (at < pos) { last = at; at = doc_next(at); }
    return last;
}

static int advance(int col, char c) { return c == '\t' ? (col / DOC_TAB + 1) * DOC_TAB : col + 1; }

int doc_col(int pos) {
    int col = 0;
    for (int p = doc_line(doc_line_of(pos)); p < pos; p = doc_next(p)) col = advance(col, g_text[p]);
    return col;
}

int doc_at(int line, int col) {
    if (line < 0) return 0;
    if (line >= g_lines) return g_len;
    int p = doc_line(line), end = doc_line_end(line), c = 0;
    while (p < end) {
        int n = advance(c, g_text[p]);
        if (n > col) return n - col <= col - c ? doc_next(p) : p;        /* sekmenin yakın kenarı */
        c = n;
        p = doc_next(p);
    }
    return end;
}

static int wordy(int pos) {
    unsigned char c = (unsigned char)g_text[pos];
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (tolower(c) >= 'a' && tolower(c) <= 'z');
}

int doc_word(int pos, int dir) {
    if (dir > 0) {
        while (pos < g_len && wordy(pos)) pos = doc_next(pos);
        while (pos < g_len && !wordy(pos)) pos = doc_next(pos);
        return pos;
    }
    while (pos > 0 && !wordy(doc_prev(pos))) pos = doc_prev(pos);
    while (pos > 0 && wordy(doc_prev(pos))) pos = doc_prev(pos);
    return pos;
}

/* ── İmleç ──────────────────────────────────────────────────────────────── */

int doc_sel(int *from, int *to) {
    *from = g_cur < g_anchor ? g_cur : g_anchor;
    *to   = g_cur < g_anchor ? g_anchor : g_cur;
    return g_cur != g_anchor;
}

void doc_move(int pos, int extend) {
    g_cur = pos < 0 ? 0 : pos > g_len ? g_len : pos;
    if (!extend) g_anchor = g_cur;
    g_goal = -1;
}

void doc_vmove(int lines, int extend) {
    int line = doc_line_of(g_cur) + lines, goal = g_goal < 0 ? doc_col(g_cur) : g_goal;
    if (line < 0) doc_move(0, extend);
    else if (line >= g_lines) doc_move(g_len, extend);
    else doc_move(doc_at(line, goal), extend);
    g_goal = goal;
}

/* ── Değiştirme ve geri alma ────────────────────────────────────────────── */

static int apply(int pos, int del, const char *ins, int n) {
    int len = g_len - del + n;
    if (len > DOC_MAX || reserve_lines(g_lines + newlines(ins, n)) < 0) return -1;
    if (len + 1 > g_cap) {
        int cap = len + len / 4 + 4096;
        char *p = realloc(g_text, (size_t)cap);
        if (!p) return -1;
        g_text = p;
        g_cap = cap;
    }
    memmove(g_text + pos + n, g_text + pos + del, (size_t)(g_len - pos - del + 1));
    memcpy(g_text + pos, ins, (size_t)n);
    g_len = len;
    index_lines();
    return 0;
}

static void drop_steps(int from, int count) {
    for (int i = from; i < from + count; i++) {
        g_bytes -= g_step[i].del + g_step[i].ins;
        free(g_step[i].data);
    }
    memmove(g_step + from, g_step + from + count, (size_t)(g_steps - from - count) * sizeof(step_t));
    g_steps -= count;
}

/* Tek tek yazılan harfler bir adım olsun: geri al sözcük sözcük çalışır. Yeni adım gerekiyorsa 0 */
static int merge(int pos, int del, const char *s, int n) {
    step_t *k = g_done ? &g_step[g_done - 1] : 0;
    if (!k || del || n > 4 || g_done == g_saved || k->del || k->pos + k->ins != pos || k->ins > 200 ||
        *s == '\n' || k->data[k->ins - 1] == '\n' || (*s != ' ' && k->data[k->ins - 1] == ' ')) return 0;
    char *d = realloc(k->data, (size_t)(k->ins + n));
    if (!d) return 0;
    memcpy(d + k->ins, s, (size_t)n);
    k->data = d;
    k->ins += n;
    g_bytes += n;
    return 1;
}

static int replace(int pos, int del, const char *s, int n) {
    if (!del && !n) return 0;
    char *old = malloc((size_t)(del + n));               /* geri alınamayacak değişiklik yapılmaz */
    if (!old) return -1;
    memcpy(old, g_text + pos, (size_t)del);
    memcpy(old + del, s, (size_t)n);
    if (apply(pos, del, s, n) < 0) { free(old); return -1; }

    if (g_saved > g_done) g_saved = -1;                  /* geri alınmış durum artık yok */
    drop_steps(g_done, g_steps - g_done);
    if (merge(pos, del, s, n)) {
        free(old);
    } else {
        while (g_steps && (g_steps == UNDO_MAX || g_bytes + del + n > UNDO_BYTES)) {
            drop_steps(0, 1);
            g_saved = g_saved > 0 ? g_saved - 1 : -1;
        }
        step_t k = { pos, del, n, g_cur, g_anchor, old };
        g_step[g_steps++] = k;
        g_done = g_steps;
        g_bytes += del + n;
    }
    doc_move(pos + n, 0);
    return 0;
}

int doc_insert(const char *s, int n) {
    int from, to;
    doc_sel(&from, &to);
    return replace(from, to - from, s, n);
}

int doc_erase(int dir) {
    int from, to;
    if (!doc_sel(&from, &to)) {
        if (dir < 0) from = doc_prev(g_cur);
        else         to = doc_next(g_cur);
    }
    return replace(from, to - from, "", 0);
}

int doc_undo(void) {
    if (!g_done) return 0;
    const step_t *k = &g_step[g_done - 1];
    if (apply(k->pos, k->ins, k->data, k->del) < 0) return 0;
    g_done--;
    doc_move(k->cur, 0);
    g_anchor = k->anchor;
    return 1;
}

int doc_redo(void) {
    if (g_done >= g_steps) return 0;
    const step_t *k = &g_step[g_done];
    if (apply(k->pos, k->del, k->data + k->del, k->ins) < 0) return 0;
    g_done++;
    doc_move(k->pos + k->ins, 0);
    return 1;
}

/* ── Bul ────────────────────────────────────────────────────────────────── */

int doc_find(const char *what, int from, int dir) {
    int n = strlen(what), span = g_len - n + 1;
    if (!n || span <= 0) return -1;
    if (from < 0) from = span - 1;
    if (from >= span) from = dir > 0 ? 0 : span - 1;
    for (int i = 0; i < span; i++) {
        int at = dir > 0 ? (from + i) % span : (from - i + span) % span, k = 0;
        while (k < n && tolower((unsigned char)g_text[at + k]) == tolower((unsigned char)what[k])) k++;
        if (k == n) return at;
    }
    return -1;
}

/* ── Dosya ──────────────────────────────────────────────────────────────── */

static void adopt(char *text, int len, int cap) {
    free(g_text);
    g_text = text;
    g_len = len;
    g_cap = cap;
    drop_steps(0, g_steps);
    g_done = g_saved = 0;
    doc_move(0, 0);
}

int doc_new(void) {
    char *t = reserve_lines(1) < 0 ? 0 : malloc(4096);
    if (!t) { errno = ENOMEM; return DOC_ERR; }
    t[0] = '\0';
    adopt(t, 0, 4096);
    g_crlf = g_bom = 0;
    index_lines();
    return DOC_OK;
}

int doc_load(const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) return DOC_ERR;
    if (!S_ISREG(st.st_mode)) { errno = EINVAL; return DOC_ERR; }        /* aygıt okumak pencereyi dondurabilir */
    if (st.st_size > DOC_MAX) return DOC_BIG;
    int fd = open(path, O_RDONLY), n = 0, r = 0, cap = (int)st.st_size + 4096;
    if (fd < 0) return DOC_ERR;
    char *t = malloc((size_t)cap);
    if (!t) { close(fd); errno = ENOMEM; return DOC_ERR; }
    while (n < cap - 1 && (r = read(fd, t + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    if (r < 0) { free(t); return DOC_ERR; }
    if (n > DOC_MAX) { free(t); return DOC_BIG; }
    int crlf = 0, bom = n >= 3 && !memcmp(t, "\xEF\xBB\xBF", 3), o = 0, lf = 0;
    for (int i = bom ? 3 : 0; i < n; i++) {
        if (!t[i]) { free(t); return DOC_BINARY; }
        if (t[i] == '\n') lf++;
        if (t[i] == '\r' && i + 1 < n && t[i + 1] == '\n') crlf++;
    }
    if (reserve_lines(lf + 1) < 0) { free(t); errno = ENOMEM; return DOC_ERR; }
    /* Satır sonları karışıksa dokunma: kaydedince her satır değişmiş olurdu */
    g_crlf = crlf && crlf == lf;
    g_bom = bom;
    for (int i = bom ? 3 : 0; i < n; i++) if (!(g_crlf && t[i] == '\r' && t[i + 1] == '\n')) t[o++] = t[i];
    t[o] = '\0';
    adopt(t, o, cap);
    index_lines();
    return DOC_OK;
}

static int put(int fd, const char *p, int n) {
    while (n > 0) {
        int w = write(fd, p, n);
        if (w <= 0) { if (!w) errno = ENOSPC; return -1; }
        p += w;
        n -= w;
    }
    return 0;
}

static int write_all(const char *path) {
    int fd = creat(path), r = 0;
    if (fd < 0) return -1;
    if (g_bom) r = put(fd, "\xEF\xBB\xBF", 3);
    if (!g_crlf) { if (!r) r = put(fd, g_text, g_len); }
    else for (int i = 0; !r && i < g_lines; i++) {
        r = put(fd, g_text + doc_line(i), doc_line_end(i) - doc_line(i));
        if (!r && i < g_lines - 1) r = put(fd, "\r\n", 2);
    }
    int e = errno;
    if (close(fd) < 0 && !r) return -1;                  /* son yazma diske inemedi */
    errno = e;
    return r;
}

int doc_save(const char *path) {
    char tmp[ZX_PATH_MAX];
    struct stat st;
    int r, there = stat(path, &st) == 0;
    if (there && !S_ISREG(st.st_mode)) { errno = EISDIR; return DOC_ERR; }
    /* Önce yanına yaz, sonra yerine koy: disk dolar ya da elektrik giderse eski ya da yeni dosya tam kalır */
    if (there && strlen(path) + 2 < ZX_PATH_MAX) {
        strcpy(tmp, path);
        strcat(tmp, "~");
        if (stat(tmp, &st) == 0) r = write_all(path);        /* o adda başka bir dosya var: ona dokunma */
        else {
            r = write_all(tmp);
            if (r < 0) { int e = errno; unlink(tmp); errno = e; }
            else if ((r = unlink(path)) < 0) { int e = errno; unlink(tmp); errno = e; }
            else if ((r = rename(tmp, path)) < 0 && (r = write_all(path)) == 0) unlink(tmp);
        }
    } else {
        r = write_all(path);
    }
    if (r < 0) return DOC_ERR;
    g_saved = g_done;
    return DOC_OK;
}
