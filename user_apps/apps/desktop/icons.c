/* =============================================================================
 * ZeruX OS — Masaüstü: simgeler (veri ve yerleşim)
 * File: user_apps/apps/desktop/icons.c
 * =============================================================================
 */
#include "icons.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "zui.h"

static icon_t g_icon[IC_MAX], g_old[IC_MAX];
static int    g_count;
static char   g_dir[ZX_PATH_MAX];
static int    g_x, g_y, g_cols = 1, g_rows = 1;
static char   g_saved[IC_MAX * 64];              /* yer dosyası: "sütun satır ad" satırları */

void icons_layout(int x, int y, int cols, int rows) {
    g_x = x;
    g_y = y;
    g_cols = cols < 1 ? 1 : cols;
    g_rows = rows < 1 ? 1 : rows > IC_ROWS_MAX ? IC_ROWS_MAX : rows;
}

int     icons_count(void) { return g_count; }
icon_t *icons_at(int i)   { return &g_icon[i]; }

int icons_index(const char *name) {
    for (int i = 0; i < g_count; i++) if (!strcasecmp(g_icon[i].name, name)) return i;
    return -1;
}

int icons_path(int i, char *out) {
    if (g_icon[i].is_disk) { strcpy(out, "/disk/fat0"); return 0; }
    return path_join(g_dir, g_icon[i].name, out);
}

int icons_hidden(void) {
    int n = 0;
    for (int i = 0; i < g_count; i++) n += g_icon[i].cell < 0;
    return n;
}

/* ── Izgara ─────────────────────────────────────────────────────────────── */

static int cell_ok(int col, int row) { return col >= 0 && col < g_cols && row >= 0 && row < g_rows; }

static int cell_taken(int cell) {
    for (int i = 0; i < g_count; i++) if (g_icon[i].cell == cell) return 1;
    return 0;
}

/* col, row'a en yakın boş hücre; eşitlikte soldaki sütunun üstteki satırı. Yer yoksa -1 */
static int cell_free(int col, int row) {
    int best = -1, best_d = 0;
    for (int c = 0; c < g_cols; c++) {
        for (int r = 0; r < g_rows; r++) {
            int d = (c - col) * (c - col) + (r - row) * (r - row);
            if ((best >= 0 && d >= best_d) || cell_taken(c * IC_ROWS_MAX + r)) continue;
            best = c * IC_ROWS_MAX + r;
            best_d = d;
        }
    }
    return best;
}

/* Yeni simge: sütun sütun ilk boş yer */
static int cell_next(void) {
    for (int c = 0; c < g_cols; c++)
        for (int r = 0; r < g_rows; r++)
            if (!cell_taken(c * IC_ROWS_MAX + r)) return c * IC_ROWS_MAX + r;
    return -1;
}

int icons_pos(int i, int *x, int *y) {
    if (i < 0 || i >= g_count || g_icon[i].cell < 0) return 0;
    *x = g_x + g_icon[i].cell / IC_ROWS_MAX * IC_W;
    *y = g_y + g_icon[i].cell % IC_ROWS_MAX * IC_H;
    return 1;
}

int icons_hit(int px, int py) {
    int x, y;
    for (int i = 0; i < g_count; i++)
        if (icons_pos(i, &x, &y) && zui_pt_in(px, py, x + 6, y + 2, IC_W - 12, IC_H - 6)) return i;
    return -1;
}

int icons_near(int from, int dx, int dy) {
    int fx = g_x, fy = g_y, x, y, best = -1, best_d = 0;
    if (!icons_pos(from, &fx, &fy)) from = -1;
    for (int i = 0; i < g_count; i++) {
        if (i == from || !icons_pos(i, &x, &y)) continue;
        int along = (x - fx) * dx + (y - fy) * dy, off = dx ? y - fy : x - fx;
        if (off < 0) off = -off;
        if (from >= 0 && along <= 0) continue;
        int d = along + off * 3;                          /* aynı satır/sütundaki önce gelsin */
        if (best < 0 || d < best_d) { best = i; best_d = d; }
    }
    return best >= 0 ? best : from;
}

/* ── Yer dosyası ────────────────────────────────────────────────────────── */

int icons_load(const char *path) {
    int fd = open(path, O_RDONLY), n = 0, r;
    g_saved[0] = '\0';
    if (fd < 0) return -1;
    while (n < (int)sizeof(g_saved) - 1 && (r = read(fd, g_saved + n, sizeof(g_saved) - 1 - n)) > 0) n += r;
    close(fd);
    g_saved[n] = '\0';
    return 0;
}

int icons_save(const char *path) {
    int n = 0;
    for (int i = 0; i < g_count; i++) {
        char line[ZX_NAME_MAX + 32];
        int c = g_icon[i].cell;
        if (c < 0) continue;
        int len = snprintf(line, sizeof(line), "%d %d %s\n", c / IC_ROWS_MAX, c % IC_ROWS_MAX, g_icon[i].name);
        if (n + len >= (int)sizeof(g_saved)) break;
        memcpy(g_saved + n, line, len);
        n += len;
    }
    g_saved[n] = '\0';
    int fd = creat(path);
    if (fd < 0) return -1;
    int w = write(fd, g_saved, n);
    close(fd);
    return w == n ? 0 : -1;
}

/* Kayıtlı hücre; dosya elle bozulmuş olabilir, bu yüzden her değer denetlenir. -1: yok */
static int saved_cell(const char *name) {
    int len = strlen(name);
    for (const char *p = g_saved; *p; ) {
        const char *nl = strchr(p, '\n'), *a = strchr(p, ' '), *b = a ? strchr(a + 1, ' ') : 0;
        if (!nl) nl = p + strlen(p);
        if (b && b < nl && nl - b - 1 == len && !strncmp(b + 1, name, len)) {
            int c = atoi(p), r = atoi(a + 1);
            return cell_ok(c, r) ? c * IC_ROWS_MAX + r : -1;
        }
        p = *nl ? nl + 1 : nl;
    }
    return -1;
}

/* ── Klasörle eşitleme ──────────────────────────────────────────────────── */

static icon_t *add(const char *name, int is_dir, int is_disk, uint32_t size) {
    icon_t *k = &g_icon[g_count++];
    memset(k, 0, sizeof(*k));
    strncpy(k->name, name, sizeof(k->name) - 1);
    k->is_dir = is_dir;
    k->is_disk = is_disk;
    k->size = size;
    k->cell = -1;
    return k;
}

int icons_sync(const char *dir) {
    int n = files_list(dir), old = g_count, same = !strcmp(g_dir, dir), changed = !same;
    if (n < 0) return 0;                                  /* klasör okunamadı: eski görüntü kalsın */
    if (same) {                                           /* çoğu zaman hiçbir şey değişmemiştir */
        changed = old != 1 + (n > IC_MAX - 1 ? IC_MAX - 1 : n);
        for (int i = 1; i < old && !changed; i++) {
            const ex_file_t *f = files_at(i - 1);
            changed = strcmp(f->name, g_icon[i].name) || f->is_dir != g_icon[i].is_dir;
            g_icon[i].size = f->size;
        }
        if (!changed) return 0;
    }
    memcpy(g_old, g_icon, sizeof(g_icon[0]) * old);
    strcpy(g_dir, dir);
    g_count = 0;
    add(DISK_NAME, 1, 1, 0);
    for (int i = 0; i < n && g_count < IC_MAX; i++) add(files_at(i)->name, files_at(i)->is_dir, 0, files_at(i)->size);

    /* Önce yeri belli olanlar: yeni gelen dosya onların yerini kapmasın */
    for (int i = 0; i < g_count; i++) {
        for (int k = 0; same && k < old; k++) {
            if (strcmp(g_old[k].name, g_icon[i].name)) continue;
            g_icon[i].cell = g_old[k].cell;
            g_icon[i].sel = g_old[k].sel;
            break;
        }
        if (g_icon[i].cell >= 0) continue;
        int c = saved_cell(g_icon[i].name);
        if (c >= 0 && !cell_taken(c)) g_icon[i].cell = c;
    }
    for (int i = 0; i < g_count; i++) if (g_icon[i].cell < 0) g_icon[i].cell = cell_next();
    return 1;
}

/* ── Seçim ve taşıma ────────────────────────────────────────────────────── */

int icons_selected(void) {
    int n = 0;
    for (int i = 0; i < g_count; i++) n += g_icon[i].sel;
    return n;
}

void icons_select(int only) {
    for (int i = 0; i < g_count; i++) g_icon[i].sel = i == only;
}

void icons_select_rect(int x0, int y0, int x1, int y1, int keep) {
    int x, y, t;
    if (x0 > x1) { t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { t = y0; y0 = y1; y1 = t; }
    for (int i = 0; i < g_count; i++) {
        int in = icons_pos(i, &x, &y) && x0 < x + IC_W - 14 && x1 >= x + 14 && y0 < y + IC_H - 10 && y1 >= y + 4;
        g_icon[i].sel = in || (keep && g_icon[i].sel);
    }
}

static int round_div(int a, int b) { return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b); }

void icons_move(int dx, int dy) {
    static int want[IC_MAX];
    int dc = round_div(dx, IC_W), dr = round_div(dy, IC_H);
    if (!dc && !dr) return;
    for (int i = 0; i < g_count; i++) {                   /* taşınanlar birbirinin yerini tutmasın */
        want[i] = g_icon[i].sel ? g_icon[i].cell : -1;
        if (g_icon[i].sel) g_icon[i].cell = -1;
    }
    for (int i = 0; i < g_count; i++) {
        if (want[i] < 0) continue;
        int c = want[i] / IC_ROWS_MAX + dc, r = want[i] % IC_ROWS_MAX + dr;
        c = c < 0 ? 0 : c >= g_cols ? g_cols - 1 : c;
        r = r < 0 ? 0 : r >= g_rows ? g_rows - 1 : r;
        g_icon[i].cell = cell_free(c, r);
    }
}

void icons_place(int i, int x, int y) {
    int c = (x - g_x) / IC_W, r = (y - g_y) / IC_H;
    if (i < 0 || i >= g_count) return;
    g_icon[i].cell = -1;
    g_icon[i].cell = cell_free(c < 0 ? 0 : c >= g_cols ? g_cols - 1 : c, r < 0 ? 0 : r >= g_rows ? g_rows - 1 : r);
}

void icons_arrange(void) {
    for (int i = 0; i < g_count; i++) g_icon[i].cell = -1;
    for (int i = 0; i < g_count; i++) g_icon[i].cell = cell_next();      /* liste zaten sıralı */
}

/* ── Etiket ─────────────────────────────────────────────────────────────── */

int icons_label(const char *name, char a[48], char b[48]) {
    int n = zui_utf8_count(name, strlen(name));
    b[0] = '\0';
    if (n <= IC_LINE) { strcpy(a, name); return 1; }
    int cut = IC_LINE;                                    /* mümkünse boşluktan böl */
    for (int i = IC_LINE; i > 3; i--) if (*zui_utf8_skip(name, i) == ' ') { cut = i; break; }
    const char *rest = zui_utf8_skip(name, cut);
    memcpy(a, name, rest - name);
    a[rest - name] = '\0';
    if (*rest == ' ') rest++;
    int left = zui_utf8_count(rest, strlen(rest)), fit = left > IC_LINE ? IC_LINE - 2 : left;
    int bytes = (int)(zui_utf8_skip(rest, fit) - rest);
    memcpy(b, rest, bytes);
    strcpy(b + bytes, left > IC_LINE ? ".." : "");
    return 2;
}
