/* =============================================================================
 * ZeruX OS — Metin Düzenleyici: dosya seçme kutusu
 * File: user_apps/apps/editor/choose.c
 * =============================================================================
 */
#include "choose.h"
#include "files.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "sys/stat.h"

#define W      460
#define H      340
#define ROW    20
#define ROWS   10
#define LIST_Y 58

static int           g_on, g_save, g_x, g_y, g_sel, g_top;
static char          g_dir[ZX_PATH_MAX];
static zui_textbox_t g_name;
static zui_button_t  g_ok, g_cancel;

int choose_active(void) { return g_on; }
int choose_saving(void) { return g_save; }

/* Satır 0 üst klasördür, dosyalar 1'den başlar */
static int rows(void) { return files_count() + 1; }

static void enter(const char *dir) {
    char want[ZX_PATH_MAX];
    strcpy(want, dir);
    if (files_list(want) < 0) { files_list(g_dir); return; }        /* açılamadı: yerinde kal */
    strcpy(g_dir, want);
    g_sel = -1;
    g_top = 0;
}

void choose_open(int save, const char *path) {
    struct stat st;
    char dir[ZX_PATH_MAX], name[ZX_PATH_MAX] = "";
    strcpy(dir, path);
    if (stat(path, &st) < 0 || !S_ISDIR(st.st_mode)) { path_parent(path, dir); strcpy(name, path_name(path)); }
    strcpy(g_dir, "/");
    enter(dir);
    g_on = 1;
    g_save = save;
    zui_textbox_init(&g_name, 0, 0, W - 32, 28, tr("File name"));
    zui_textbox_set(&g_name, save ? name : "");
    g_name.state = ZUI_STATE_FOCUSED;
    zui_button_init(&g_ok, 0, 0, 0, 88, 28, save ? tr("Save") : tr("Open"), 1);
    zui_button_init(&g_cancel, 0, 0, 0, 88, 28, tr("Cancel"), 0);
}

void choose_draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    g_x = (s->w - W) / 2;
    g_y = (s->h - H) / 2;
    zui_draw_panel(s, g_x, g_y, W, H, 1);
    zui_draw_text_over(s, g_x + 16, g_y + 12, g_save ? tr("Save as") : tr("Open file"), t->accent_hi);
    zui_draw_text_clipped(s, g_x + 16, g_y + 34, W - 32, g_dir, t->text_dim, 0, t->panel);
    zui_fill_rect(s, g_x + 16, g_y + LIST_Y, W - 32, ROWS * ROW, t->bg_deep);
    for (int i = 0; i < ROWS && g_top + i < rows(); i++) {
        int r = g_top + i, y = g_y + LIST_Y + i * ROW, dir = !r || files_at(r - 1)->is_dir;
        if (r == g_sel) zui_fill_rect(s, g_x + 16, y, W - 46, ROW, t->title_top);
        zui_draw_text_over(s, g_x + 24, y + 2, dir ? ">" : " ", t->accent);
        zui_draw_text_clipped(s, g_x + 40, y + 2, W - 80, r ? files_at(r - 1)->name : tr(".. (parent folder)"), dir ? t->accent_hi : t->text, 0, 0);
    }
    zui_draw_scrollbar(s, g_x + W - 28, g_y + LIST_Y, ROWS * ROW, rows(), ROWS, g_top);
    g_name.x = g_x + 16;
    g_name.y = g_y + LIST_Y + ROWS * ROW + 8;
    zui_textbox_draw(s, &g_name);
    g_ok.x = g_x + W - 200;
    g_cancel.x = g_x + W - 104;
    g_ok.y = g_cancel.y = g_y + H - 38;
    zui_button_draw(s, &g_ok);
    zui_button_draw(s, &g_cancel);
}

/* Kutudaki ad ("/" ile başlarsa tam yol) klasörse içine girer, dosyaysa seçer */
static int confirm(char *out) {
    struct stat st;
    const char *n = g_name.text;
    if (!n[0]) return 1;
    if (n[0] == '/') { if (strlen(n) >= ZX_PATH_MAX) return 1; strcpy(out, n); }
    else if (path_join(g_dir, n, out) < 0) return 1;
    if (stat(out, &st) == 0 && S_ISDIR(st.st_mode)) { enter(out); zui_textbox_set(&g_name, ""); return 1; }
    g_on = 0;
    return 2;
}

static void pick(int r) {
    g_sel = r;
    if (r > 0 && !files_at(r - 1)->is_dir) zui_textbox_set(&g_name, files_at(r - 1)->name);
}

static int open_row(int r, char *out) {
    char p[ZX_PATH_MAX];
    if (!r) { path_parent(g_dir, p); enter(p); return 1; }
    if (!files_at(r - 1)->is_dir) return confirm(out);
    if (path_join(g_dir, files_at(r - 1)->name, p) == 0) enter(p);
    return 1;
}

int choose_event(const struct zx_event *ev, char *out) {
    static int last_row = -1, last_ms;
    int r;
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_ESC) { g_on = 0; return 1; }
        if (ev->a == ZX_KEY_UP || ev->a == ZX_KEY_DOWN) {
            r = g_sel + (ev->a == ZX_KEY_DOWN ? 1 : -1);
            if (r < 0 || r >= rows()) return 0;
            pick(r);
            if (r < g_top) g_top = r;
            if (r >= g_top + ROWS) g_top = r - ROWS + 1;
            return 1;
        }
        if (ev->a == ZX_KEY_ENTER) return g_sel >= 0 && (!g_sel || files_at(g_sel - 1)->is_dir) ? open_row(g_sel, out) : confirm(out);
        g_sel = -1;                                                  /* ad elle yazılıyor */
        return zui_textbox_event(&g_name, ev) != 0;
    }
    if (ev->type == ZX_EV_MOUSE_WHEEL) {
        g_top -= ev->a * 3;
        if (g_top > rows() - ROWS) g_top = rows() - ROWS;
        if (g_top < 0) g_top = 0;
        return 1;
    }
    if (ev->type == ZX_EV_MOUSE_DOWN && zui_pt_in(ev->x, ev->y, g_x + 16, g_y + LIST_Y, W - 46, ROWS * ROW)) {
        int now = uptime_ms(), dbl;
        r = g_top + (ev->y - g_y - LIST_Y) / ROW;
        if (r >= rows()) return 0;
        dbl = r == last_row && now - last_ms < 450;
        last_row = dbl ? -1 : r;
        last_ms = now;
        pick(r);
        return dbl ? open_row(r, out) : 1;
    }
    if ((r = zui_button_event(&g_ok, ev)) == 1) return g_sel > 0 && files_at(g_sel - 1)->is_dir ? open_row(g_sel, out) : confirm(out);
    if (r) return 1;
    if ((r = zui_button_event(&g_cancel, ev)) == 1) g_on = 0;
    return r != 0;
}
