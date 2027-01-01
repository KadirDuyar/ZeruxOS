/* =============================================================================
 * ZeruX OS — Masaüstü
 * File: user_apps/apps/desktop/main.c
 * =============================================================================
 * Masaüstü penceresi: kullanıcının desktop klasöründekiler ($HOME/desktop) simge olarak görünür.
 *   Fare:   tık seçer, Ctrl+tık ekler, boş alanda sürüklemek alan seçer, simge sürüklenir
 *           (boşluğa: yer değiştirir, klasöre: içine taşır, dock'a: o programla açar)
 *   Tuşlar: oklar, Enter, F2, Delete, F5, Ctrl+A/C/X/V, Esc; PrtSc ekran görüntüsü (Alt ile öndeki pencere)
 * Dock ve üst çubuk ayrı dosyalardadır; hepsi aynı döngüde döner.
 *
 *   desktop         login.elf oturum açılınca başlatır; çıkış kodu 0 = oturum kapatıldı
 *   desktop test    kendi kendini sınar
 */
#include "shell.h"
#include "apptest.h"
#include "errno.h"
#include "hesap.h"
#include "lang.h"
#include "stdlib.h"
#include "string.h"
#include "sys/stat.h"

#define abs(v)    ((v) < 0 ? -(v) : (v))
#define DRAG_MIN  5                      /* bu kadar piksel oynamadan sürükleme sayılmaz */
#define DBL_MS    450
#define SYNC_MS   2000

enum { DRAG_NONE, DRAG_PRESS, DRAG_ICONS, DRAG_BAND };
enum { M_OPEN = 1, M_EDIT, M_COPY, M_CUT, M_PASTE, M_RENAME, M_DELETE, M_PROPS, M_NEWDIR, M_NEWFILE, M_ARRANGE, M_REFRESH,
       M_DOCK_NEW, M_DOCK_HIDE, M_USER, M_USER_SETTINGS, M_LOGOUT };
enum { DLG_NEWDIR, DLG_NEWFILE, DLG_RENAME, DLG_DELETE, DLG_LOGOUT, DLG_PROPS, DLG_ERROR };

static zui_window_t  g_desk, g_pop, g_dlg;
static zui_menu_t    g_menu;
static int           g_menu_app, g_menu_x, g_menu_y, g_menu_wait;        /* wait: menüyü açan düğme hâlâ basılı */
static int           g_kind, g_cur = -1;                                 /* g_cur: klavyenin üstünde durduğu simge */
static int           g_new_x, g_new_y;                                   /* yeni dosyanın konacağı yer */
static int           g_drag, g_sx, g_sy, g_mx, g_my, g_keep;
static zui_textbox_t g_input;
static zui_button_t  g_ok, g_cancel;
static char          g_dir[ZX_PATH_MAX];                                 /* $HOME/desktop */
static char          g_cfg[ZX_PATH_MAX], g_msg[ZX_PATH_MAX + 64], g_target[ZX_NAME_MAX];

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void label_line(zui_surface_t *s, int32_t x, int32_t y, const char *text, int sel) {
    const zui_theme_t *t = zui_theme_get();
    int32_t tx = x + (IC_W - zui_text_width(text)) / 2;
    if (!sel) zui_draw_text_over(s, tx + 1, y + 1, text, t->black);      /* açık renkli duvar kağıdında da okunsun */
    zui_draw_text_over(s, tx, y, text, t->white);
}

static void draw_icon(zui_surface_t *s, int i, int32_t x, int32_t y, int drop) {
    const zui_theme_t *t = zui_theme_get();
    const icon_t *k = icons_at(i);
    char a[48], b[48];
    if (drop || k->sel) glass(s, x + 2, y, IC_W - 4, IC_H - 2, 8, drop ? t->ok : t->accent, 100);
    else if (i == g_cur) zui_draw_round_rect(s, x + 2, y, IC_W - 4, IC_H - 2, 8, t->border);
    art_draw(s, x + (IC_W - IC_ART) / 2, y + 6, k);
    int lines = icons_label(k->is_disk ? "Disk" : k->name, a, b);
    label_line(s, x, y + 58, a, k->sel);
    if (lines == 2) label_line(s, x, y + 74, b, k->sel);
}

/* Farenin altındaki, içine bırakılabilecek klasör; yoksa -1 */
static int drop_folder(int x, int y) {
    int i = icons_hit(x, y);
    return i >= 0 && icons_at(i)->is_dir && !icons_at(i)->sel ? i : -1;
}

static void paint(int32_t x, int32_t y, int32_t w, int32_t h) {
    zui_surface_t *s = &g_desk.surf;
    const zui_theme_t *t = zui_theme_get();
    int ix, iy;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > s->w) w = s->w - x;
    if (y + h > s->h) h = s->h - y;
    if (w <= 0 || h <= 0) return;
    wall_copy(s, x, y, x, y, w, h);
    zui_set_clip(s, x, y, w, h);
    int into = g_drag == DRAG_ICONS ? drop_folder(g_mx, g_my) : -1;
    for (int i = 0; i < icons_count(); i++)
        if (icons_pos(i, &ix, &iy) && ix < x + w && ix + IC_W > x && iy < y + h && iy + IC_H > y)
            draw_icon(s, i, ix, iy, i == into);
    if (g_drag == DRAG_ICONS) {
        for (int i = 0; i < icons_count(); i++)
            if (icons_at(i)->sel && icons_pos(i, &ix, &iy))
                art_ghost(s, ix + g_mx - g_sx + (IC_W - IC_ART) / 2, iy + g_my - g_sy + 6, icons_at(i));
    } else if (g_drag == DRAG_BAND) {
        int32_t bx = g_sx < g_mx ? g_sx : g_mx, by = g_sy < g_my ? g_sy : g_my;
        int32_t bw = abs(g_mx - g_sx) + 1, bh = abs(g_my - g_sy) + 1;
        blend_rect(s, bx, by, bw, bh, t->accent, 60);
        zui_draw_rect(s, bx, by, bw, bh, t->accent_hi);
    }
    zui_reset_clip(s);
    zui_win_present_rect(&g_desk, x, y, w, h);
}

static void paint_all(void) { paint(0, 0, g_desk.surf.w, g_desk.surf.h); }

/* Sürüklemenin ekranda kapladığı alan (hayaletler ya da seçim çerçevesi) */
static void drag_bounds(struct zx_rect *r) {
    int x, y, x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = x1;
    if (g_drag == DRAG_BAND) {
        x0 = g_sx < g_mx ? g_sx : g_mx; x1 = g_sx + g_mx - x0;
        y0 = g_sy < g_my ? g_sy : g_my; y1 = g_sy + g_my - y0;
    } else {
        for (int i = 0; i < icons_count(); i++) {
            if (!icons_at(i)->sel || !icons_pos(i, &x, &y)) continue;
            x += g_mx - g_sx;
            y += g_my - g_sy;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x + IC_W > x1) x1 = x + IC_W;
            if (y + IC_H > y1) y1 = y + IC_H;
        }
    }
    /* Değen simgelerin seçim ve hedef vurgusu da yenilensin */
    r->x = x0 - IC_W; r->y = y0 - IC_H;
    r->w = x1 - x0 + 2 * IC_W; r->h = y1 - y0 + 2 * IC_H;
}

static void paint_rects(const struct zx_rect *a, const struct zx_rect *b) {
    int32_t x0 = a->x < b->x ? a->x : b->x, y0 = a->y < b->y ? a->y : b->y;
    int32_t x1 = a->x + a->w > b->x + b->w ? a->x + a->w : b->x + b->w;
    int32_t y1 = a->y + a->h > b->y + b->h ? a->y + a->h : b->y + b->h;
    paint(x0, y0, x1 - x0, y1 - y0);
}

/* ── İletişim kutusu ────────────────────────────────────────────────────── */

static void dialog_draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_dlg.surf;
    char line[ZX_PATH_MAX + 32];
    zui_clear(s, t->panel);
    if (g_kind == DLG_NEWDIR || g_kind == DLG_NEWFILE || g_kind == DLG_RENAME) {
        zui_draw_text_over(s, 16, 14, g_kind == DLG_RENAME ? tr("New name:") : "Ad:", t->text);
        zui_textbox_draw(s, &g_input);
    } else if (g_kind == DLG_DELETE) {
        int n = icons_selected() - icons_at(0)->sel, k = 1;             /* 0: Disk, silinmez */
        while (k < icons_count() - 1 && !icons_at(k)->sel) k++;
        if (n == 1) snprintf(line, sizeof(line), "%s%s", icons_at(k)->name, icons_at(k)->is_dir ? tr(" and everything in it") : "");
        else snprintf(line, sizeof(line), tr("%d selected items will be deleted."), n);
        zui_draw_text_clipped(s, 16, 18, s->w - 32, line, t->text, 0, t->panel);
        zui_draw_text_over(s, 16, 44, tr("This cannot be undone."), t->warn);
    } else if (g_kind == DLG_LOGOUT) {
        zui_draw_text_over(s, 16, 18, tr("Open programs will be closed."), t->text);
        zui_draw_text_over(s, 16, 44, tr("Unsaved changes will be lost."), t->warn);
    } else if (g_kind == DLG_PROPS && g_cur >= 0) {
        const icon_t *k = icons_at(g_cur);
        char path[ZX_PATH_MAX] = "";
        icons_path(g_cur, path);
        snprintf(line, sizeof(line), "Ad:    %s", k->is_disk ? "Disk" : k->name);
        zui_draw_text_clipped(s, 16, 14, s->w - 32, line, t->text, 0, t->panel);
        if (k->is_dir) strcpy(line, tr("Type:     Folder"));
        else snprintf(line, sizeof(line), tr("Size:     %u bytes"), k->size);
        zui_draw_text_over(s, 16, 36, line, t->text);
        snprintf(line, sizeof(line), tr("Location: %s"), path);
        zui_draw_text_clipped(s, 16, 58, s->w - 32, line, t->text_dim, 0, t->panel);
    } else {
        zui_draw_text_clipped(s, 16, 30, s->w - 32, g_msg, t->warn, 0, t->panel);
    }
    zui_button_draw(s, &g_ok);
    if (g_kind < DLG_PROPS) zui_button_draw(s, &g_cancel);
    zui_win_present(&g_dlg);
}

static void dialog_open(int kind) {
    static const char *const TITLE[] = { TR_N("New folder"), TR_N("New text file"), TR_N("Rename"), TR_N("Delete?"), TR_N("Sign out"), TR_N("Properties"), TR_N("Desktop") };
    char name[ZX_PATH_MAX];
    if ((kind == DLG_RENAME || kind == DLG_PROPS) && g_cur < 0) return;
    zui_win_close(&g_dlg);
    if (zui_win_open(&g_dlg, tr(TITLE[kind]), (g_desk.surf.w - 380) / 2, (g_desk.surf.h - 160) / 2, 380, 130,
                     ZX_WIN_FLAG_NO_RESIZE, ZX_WIN_LAYER_NORMAL) < 0) return;
    g_kind = kind;
    if (kind == DLG_RENAME) strcpy(g_target, icons_at(g_cur)->name);
    if (kind == DLG_NEWDIR || kind == DLG_NEWFILE) {
        if (files_free_name(g_dir, kind == DLG_NEWDIR ? tr("New folder") : "yeni.txt", name) < 0) name[0] = '\0';
        zui_textbox_set(&g_input, path_name(name));
    } else if (kind == DLG_RENAME) {
        zui_textbox_set(&g_input, g_target);
    }
    g_input.state = ZUI_STATE_FOCUSED;
    g_ok.label = kind == DLG_DELETE ? tr("Delete") : kind == DLG_LOGOUT ? tr("Sign out") : tr("OK");
    g_ok.state = g_cancel.state = ZUI_STATE_NORMAL;
    dialog_draw();
}

int shell_sound(const char *name) {
    const char *av[] = { BIN_DIR "play.elf", name, 0 };
    return spawn(av[0], av);
}

void shell_error(const char *what) {
    snprintf(g_msg, sizeof(g_msg), "%s: %s", what, strerror(errno));
    shell_sound("error");
    dialog_open(DLG_ERROR);
}

/* ── Dosya işlemleri ────────────────────────────────────────────────────── */

static void save(void) { if (g_cfg[0]) icons_save(g_cfg); }

static void sync(void) {
    char cur[ZX_NAME_MAX] = "";
    if (g_cur >= 0) strcpy(cur, icons_at(g_cur)->name);
    if (!icons_sync(g_dir)) return;
    g_cur = cur[0] ? icons_index(cur) : -1;
    save();
    paint_all();
}

/* Ad değişince simge yerinde kalsın diye önce listedeki ad güncellenir */
static int rename_icon(const char *dir, const char *old, const char *name) {
    char from[ZX_PATH_MAX], to[ZX_PATH_MAX];
    int i = icons_index(old);
    if (strlen(name) >= ZX_NAME_MAX) { errno = ENAMETOOLONG; return -1; }
    if (i < 0) { errno = ENOENT; return -1; }
    if (!strcmp(old, name)) return 0;
    if (path_join(dir, old, from) < 0 || path_join(dir, name, to) < 0 || rename(from, to) < 0) return -1;
    strcpy(icons_at(i)->name, name);
    return 0;
}

static int move_selected(const char *dir) {
    char from[ZX_PATH_MAX], to[ZX_PATH_MAX];
    for (int i = 0; i < icons_count(); i++) {
        if (!icons_at(i)->sel || icons_at(i)->is_disk) continue;
        if (icons_path(i, from) < 0 || files_free_name(dir, icons_at(i)->name, to) < 0 || files_move(from, to) < 0) return -1;
    }
    return 0;
}

static int delete_selected(void) {
    char path[ZX_PATH_MAX];
    for (int i = 0; i < icons_count(); i++)
        if (icons_at(i)->sel && !icons_at(i)->is_disk && (icons_path(i, path) < 0 || files_remove(path) < 0)) return -1;
    return 0;
}

static int copy_selected(int cut) {
    static char list[FILES_CLIP_MAX];
    int n = 0;
    for (int i = 0; i < icons_count(); i++) {
        char path[ZX_PATH_MAX];
        if (!icons_at(i)->sel || icons_at(i)->is_disk || icons_path(i, path) < 0) continue;
        int len = strlen(path);
        if (n + len + 2 > (int)sizeof(list)) { errno = ENOSPC; return -1; }
        memcpy(list + n, path, len);
        n += len;
        list[n++] = '\n';
    }
    list[n] = '\0';
    return n ? files_clip_set(cut, list) : 0;
}

static int clip_count(void) {
    static char paths[FILES_CLIP_MAX];
    int cut;
    return files_clip_get(&cut, paths, sizeof(paths));
}

static void open_icon(int i) {
    char path[ZX_PATH_MAX];
    if (icons_path(i, path) < 0 || files_open(path) < 0) shell_error(icons_at(i)->name);
}

/* Giriş ekranı (login.elf) bizi bekler; oturumun öteki programlarını o kapatır */
static void logout(void) {
    bar_save_sound();
    exit(0);
}

static void dialog_accept(void) {
    char path[ZX_PATH_MAX];
    int kind = g_kind, r = 0;
    zui_win_close(&g_dlg);
    if (kind == DLG_DELETE) {
        r = delete_selected();
        int e = errno;
        sync();
        errno = e;
        if (r < 0) shell_error(tr("Cannot delete"));
        return;
    }
    if (kind == DLG_LOGOUT) logout();
    if (kind > DLG_RENAME) return;
    if (!g_input.text[0] || strchr(g_input.text, '/')) { errno = EINVAL; shell_error(tr("Name")); return; }
    if (kind == DLG_RENAME) r = rename_icon(g_dir, g_target, g_input.text);
    else {
        r = path_join(g_dir, g_input.text, path);
        if (r == 0) r = kind == DLG_NEWDIR ? mkdir(path) : files_create(path);
    }
    if (r < 0) { shell_error(g_input.text); return; }
    sync();
    int i = icons_index(g_input.text);
    if (kind != DLG_RENAME && g_new_x >= 0) icons_place(i, g_new_x, g_new_y);
    g_cur = i;
    icons_select(i);
    save();
    paint_all();
}

static void dialog_tick(void) {
    struct zx_event ev;
    int dirty = 0;
    while (g_dlg.id >= 0 && zui_win_poll(&g_dlg, &ev, 0) == 1) {
        int typing = g_kind <= DLG_RENAME, r;
        if (ev.type == ZX_EV_CLOSE) { zui_win_close(&g_dlg); return; }
        if (ev.type == ZX_EV_KEY_DOWN) {
            if (ev.a == ZX_KEY_ESC)   { zui_win_close(&g_dlg); return; }
            if (ev.a == ZX_KEY_ENTER) { dialog_accept(); return; }
            if (typing) dirty |= zui_textbox_event(&g_input, &ev);
            continue;
        }
        if ((r = zui_button_event(&g_ok, &ev)) == 1) { dialog_accept(); return; }
        dirty |= r;
        if (g_kind >= DLG_PROPS) continue;
        if ((r = zui_button_event(&g_cancel, &ev)) == 1) { zui_win_close(&g_dlg); return; }
        dirty |= r;
    }
    if (dirty && g_dlg.id >= 0) dialog_draw();
}

/* ── Menü: ayrı bir üst pencere, böylece dock'un ve pencerelerin üstünde açılır ─── */

static void menu_close(void) {
    zui_menu_close(&g_menu);
    zui_win_close(&g_pop);
}

static void menu_draw(void) {
    zui_clear(&g_pop.surf, zui_theme_get()->bg_deep);
    zui_menu_draw(&g_pop.surf, &g_menu);
    zui_win_present(&g_pop);
}

static void menu_open(int32_t x, int32_t y, int32_t limit_h) {
    zui_menu_show(&g_menu, x, y, g_desk.surf.w, limit_h);
    g_menu_x = g_menu.x;
    g_menu_y = g_menu.y;
    g_menu.x = g_menu.y = 0;
    if (zui_win_open(&g_pop, "", g_menu_x, g_menu_y, g_menu.w, g_menu.h,
                     ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_FOCUS | ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_TASKBAR) < 0) {
        zui_menu_close(&g_menu);
        return;
    }
    g_menu_wait = 1;
    menu_draw();
    zwin_set_visible(g_pop.id, 1);
}

static void menu_icons(int32_t x, int32_t y) {
    int n = icons_selected(), disk = icons_at(g_cur)->is_disk;
    menu_close();
    zui_menu_init(&g_menu);
    zui_menu_add(&g_menu, M_OPEN, tr("Open"), 0);
    zui_menu_add(&g_menu, M_EDIT, tr("Edit"), n != 1 || icons_at(g_cur)->is_dir);
    zui_menu_add_sep(&g_menu);
    zui_menu_add(&g_menu, M_COPY, tr("Copy"), disk && n == 1);
    zui_menu_add(&g_menu, M_CUT, tr("Cut"), disk && n == 1);
    zui_menu_add(&g_menu, M_RENAME, tr("Rename"), disk || n != 1);
    zui_menu_add(&g_menu, M_DELETE, tr("Delete"), disk && n == 1);
    zui_menu_add_sep(&g_menu);
    zui_menu_add(&g_menu, M_PROPS, tr("Properties"), n != 1);
    menu_open(x, y, g_desk.surf.h);
}

static void menu_blank(int32_t x, int32_t y) {
    menu_close();
    g_new_x = x;
    g_new_y = y;
    zui_menu_init(&g_menu);
    zui_menu_add(&g_menu, M_NEWDIR, tr("New folder"), 0);
    zui_menu_add(&g_menu, M_NEWFILE, tr("New text file"), 0);
    zui_menu_add_sep(&g_menu);
    zui_menu_add(&g_menu, M_PASTE, tr("Paste"), !clip_count());
    zui_menu_add(&g_menu, M_ARRANGE, tr("Sort icons"), 0);
    zui_menu_add(&g_menu, M_REFRESH, tr("Refresh"), 0);
    menu_open(x, y, g_desk.surf.h);
}

int shell_dragging(void)  { return g_drag == DRAG_ICONS; }
int shell_menu_open(void) { return g_pop.id >= 0; }

void shell_dock_menu(int app, int32_t x, int32_t y) {
    int n = 0;
    for (int i = 0; i < wins_count(); i++) n += wins_at(i)->app == app && wins_at(i)->state != ZX_WIN_STATE_MINIMIZED;
    menu_close();
    g_menu_app = app;
    zui_menu_init(&g_menu);
    zui_menu_add(&g_menu, M_DOCK_NEW, tr("New window"), 0);
    zui_menu_add(&g_menu, M_DOCK_HIDE, tr("Minimize its windows"), !n);
    menu_open(x, y, y);
}

void shell_user_menu(int32_t x, int32_t y) {
    static char who[48];
    hesap_t me;
    menu_close();
    if (hesap_me(&me) < 0) { shell_error(tr("Account")); return; }
    if (me.rol == ROL_SYSTEM) strcpy(who, me.ad);
    else snprintf(who, sizeof(who), "%s (%s)", me.ad, me.rol == ROL_YONETICI ? tr("administrator") : tr("standard"));
    zui_menu_init(&g_menu);
    zui_menu_add(&g_menu, M_USER, who, 1);
    zui_menu_add_sep(&g_menu);
    zui_menu_add(&g_menu, M_USER_SETTINGS, tr("User settings"), 0);
    zui_menu_add(&g_menu, M_LOGOUT, tr("Sign out"), 0);
    menu_open(x, y, g_desk.surf.h);
}

static void command(int id) {
    char last[ZX_PATH_MAX] = "";
    switch (id) {
        case M_OPEN:
            for (int i = 0, n = 0; i < icons_count() && n < 8; i++) if (icons_at(i)->sel) { open_icon(i); n++; }
            break;
        case M_EDIT:
            if (g_cur >= 0 && (icons_path(g_cur, last) < 0 || files_edit(last) < 0)) shell_error(tr("Editor"));
            break;
        case M_COPY:    if (copy_selected(0) < 0) shell_error(tr("Clipboard")); break;
        case M_CUT:     if (copy_selected(1) < 0) shell_error(tr("Clipboard")); break;
        case M_PASTE:
            if (files_paste(g_dir, last) < 0) shell_error(tr("Cannot paste"));
            sync();
            break;
        case M_RENAME:  if (g_cur >= 0 && !icons_at(g_cur)->is_disk && icons_selected() == 1) dialog_open(DLG_RENAME); break;
        case M_DELETE:  if (icons_selected() > icons_at(0)->sel) dialog_open(DLG_DELETE); break;     /* 0: Disk */
        case M_PROPS:   dialog_open(DLG_PROPS); break;
        case M_NEWDIR:  dialog_open(DLG_NEWDIR); break;
        case M_NEWFILE: dialog_open(DLG_NEWFILE); break;
        case M_ARRANGE: icons_arrange(); save(); paint_all(); break;
        case M_REFRESH: sync(); paint_all(); break;
        case M_USER_SETTINGS: bar_settings("users"); break;
        case M_LOGOUT: if (wins_count()) dialog_open(DLG_LOGOUT); else logout(); break;
        case M_DOCK_NEW: dock_launch(g_menu_app, 0); break;
        case M_DOCK_HIDE:
            for (int i = 0; i < wins_count(); i++) if (wins_at(i)->app == g_menu_app) zwin_minimize(wins_at(i)->id, 1);
            break;
        default: break;
    }
}

static void menu_apply(int r) {
    if (r > 0) { menu_close(); command(r); }
    else if (!g_menu.open) menu_close();
    else if (r) menu_draw();
}

static void menu_tick(void) {
    struct zx_event ev;
    struct zx_mouse_state m;
    while (g_pop.id >= 0 && zui_win_poll(&g_pop, &ev, 0) == 1) menu_apply(zui_menu_event(&g_menu, &ev));
    if (g_pop.id < 0 || zwin_get_mouse(&m) < 0) return;
    if (!m.buttons) g_menu_wait = 0;
    else if (!g_menu_wait && !zui_pt_in(m.x, m.y, g_menu_x, g_menu_y, g_menu.w, g_menu.h)) menu_close();
}

/* ── Fare ───────────────────────────────────────────────────────────────── */

static void press(int x, int y, int ctrl) {
    static int last_i = -1, last_ms;
    int i = icons_hit(x, y), now = uptime_ms();
    if (i >= 0 && i == last_i && now - last_ms < DBL_MS && !ctrl) {
        last_i = -1;
        g_drag = DRAG_NONE;
        open_icon(i);
        return;
    }
    last_i = i;
    last_ms = now;
    g_drag = DRAG_PRESS;
    g_keep = ctrl;
    g_sx = g_mx = x;
    g_sy = g_my = y;
    g_cur = i;
    if (i >= 0 && ctrl)                   icons_at(i)->sel = !icons_at(i)->sel;
    else if (i >= 0 && !icons_at(i)->sel) icons_select(i);
    else if (i < 0 && !ctrl)              icons_select(-1);
    paint_all();
}

static void drag_to(int x, int y) {
    struct zx_rect a, b;
    if (g_drag == DRAG_PRESS) {
        if (abs(x - g_sx) < DRAG_MIN && abs(y - g_sy) < DRAG_MIN) return;
        g_drag = g_cur < 0 ? DRAG_BAND : icons_at(g_cur)->sel ? DRAG_ICONS : DRAG_NONE;
    }
    if (g_drag == DRAG_NONE) return;
    drag_bounds(&a);
    g_mx = x;
    g_my = y;
    if (g_drag == DRAG_BAND) icons_select_rect(g_sx, g_sy, x, y, g_keep);
    else {
        int app = dock_at(x, y);
        dock_target(app >= 0 && DOCK_APP[app].takes_file ? app : -1);
    }
    drag_bounds(&b);
    paint_rects(&a, &b);
}

static void drop(int x, int y) {
    int mode = g_drag, app = dock_at(x, y);
    g_drag = DRAG_NONE;
    dock_target(-1);
    if (mode == DRAG_PRESS && g_cur >= 0 && !g_keep) icons_select(g_cur);       /* seçili grupta tek tık */
    if (mode == DRAG_ICONS) {
        int into = drop_folder(x, y);
        char path[ZX_PATH_MAX];
        if (app >= 0) {
            for (int i = 0, n = 0; DOCK_APP[app].takes_file && i < icons_count() && n < 8; i++)
                if (icons_at(i)->sel && icons_path(i, path) == 0) { dock_launch(app, path); n++; }
        } else if (y < BAR_H || wins_covering(x, y)) {
            /* Pencereye bırakma yok: simgeler yerinde kalır */
        } else if (into >= 0) {
            int r = icons_path(into, path) < 0 ? -1 : move_selected(path);
            int e = errno;
            g_cur = -1;
            sync();
            errno = e;
            if (r < 0) shell_error(tr("Cannot move"));
        } else {
            icons_move(x - g_sx, y - g_sy);
            save();
        }
    }
    if (mode != DRAG_NONE) paint_all();
}

/* ── Klavye ─────────────────────────────────────────────────────────────── */

static void key(const struct zx_event *ev) {
    if (g_menu.open) { menu_apply(zui_menu_event(&g_menu, ev)); return; }
    if (g_drag != DRAG_NONE) {
        if (ev->a == ZX_KEY_ESC) { g_drag = DRAG_NONE; dock_target(-1); paint_all(); }
        return;
    }
    if (ev->mods & ZX_MOD_CTRL) {
        int c = tolower(ev->a);
        if (c == 'c') command(M_COPY);
        if (c == 'x') command(M_CUT);
        if (c == 'v') command(M_PASTE);
        if (c == 'a') { for (int i = 0; i < icons_count(); i++) icons_at(i)->sel = 1; paint_all(); }
        return;
    }
    int dx = ev->a == ZX_KEY_RIGHT ? 1 : ev->a == ZX_KEY_LEFT ? -1 : 0;
    int dy = ev->a == ZX_KEY_DOWN ? 1 : ev->a == ZX_KEY_UP ? -1 : 0;
    if (dx || dy) {
        g_cur = icons_near(g_cur, dx, dy);
        icons_select(g_cur);
        paint_all();
        return;
    }
    switch (ev->a) {
        case ZX_KEY_ENTER:  command(M_OPEN); break;
        case ZX_KEY_F2:     command(M_RENAME); break;
        case ZX_KEY_DELETE: command(M_DELETE); break;
        case ZX_KEY_F5:     command(M_REFRESH); break;
        case ZX_KEY_ESC:    icons_select(-1); g_cur = -1; paint_all(); break;
        default: break;
    }
}

static void on_event(const struct zx_event *ev) {
    struct zx_mouse_state m;
    switch (ev->type) {
        case ZX_EV_KEY_DOWN:
            if (ev->a != ZX_KEY_PRTSC) key(ev);
            else if (shot_take((ev->mods & ZX_MOD_ALT) != 0) < 0) shell_error(tr("Screenshot"));
            else notify_text(NOTE_INFO, "notify", tr("Screenshot saved to the pictures folder"));
            break;
        case ZX_EV_MOUSE_DOWN:
            if (g_drag != DRAG_NONE) break;
            menu_close();
            if (g_dlg.id >= 0) { zwin_focus(g_dlg.id); break; }
            if (ev->a == ZX_BTN_LEFT) press(ev->x, ev->y, (ev->mods & ZX_MOD_CTRL) != 0);
            else if (ev->a == ZX_BTN_RIGHT) {
                g_cur = icons_hit(ev->x, ev->y);
                if (g_cur < 0 || !icons_at(g_cur)->sel) icons_select(g_cur);
                paint_all();
                if (g_cur >= 0) menu_icons(ev->x, ev->y);
                else            menu_blank(ev->x, ev->y);
            }
            break;
        case ZX_EV_MOUSE_MOVE: if (g_drag != DRAG_NONE) drag_to(ev->x, ev->y); break;
        case ZX_EV_MOUSE_UP:   if (ev->a == ZX_BTN_LEFT && g_drag != DRAG_NONE) drop(ev->x, ev->y); break;
        case ZX_EV_FOCUS:
            /* Bırakma olayı kaybolduysa sürükleme asılı kalmasın */
            if (!ev->a && g_drag != DRAG_NONE && zwin_get_mouse(&m) == 0 && !m.buttons) { g_drag = DRAG_NONE; dock_target(-1); paint_all(); }
            break;
        default: break;
    }
}

/* ── Kendi kendini sınama ───────────────────────────────────────────────── */

static int there(const char *path) { struct stat st; return stat(path, &st) == 0; }

static int self_test(void) {
    char T[ZX_PATH_MAX], p[ZX_PATH_MAX], a[48], b[48];
    int x, y, x2, y2;
    if (sec_data_dir(T, sizeof(T) - 32) < 0) { app_check(0, "desktop: veri klasoru"); return 1; }
    strcat(T, "/test");
    files_remove(T);
#define IN(name) (path_join(T, name, p), p)
    int made = mkdir(T) == 0 && mkdir(IN("Klasor")) == 0 && files_create(IN("a.txt")) == 0 &&
               files_create(IN("b.png")) == 0 && files_create(IN("uzun adli bir dosya.html")) == 0;

    /* Yerleşim: 3 sütun x 4 satır; Disk ilk sırada */
    icons_layout(10, 50, 3, 4);
    app_check(made && icons_sync(T) && icons_count() == 5 && icons_at(0)->is_disk && !icons_sync(T),
              "desktop: klasordeki dosyalar simge olur, degismeyen klasor yeniden kurulmaz");
    int ia = icons_index("a.txt"), ib = icons_index("b.png"), ik = icons_index("Klasor");
    app_check(icons_pos(ia, &x, &y) && icons_hit(x + IC_W / 2, y + 20) == ia && icons_hit(x + 1, y + 20) == -1 &&
              icons_hit(10 + 2 * IC_W + 40, 60) == -1, "desktop: tik simgeyi bulur, bosluk bos sayilir");

    /* Alan seçimi: ters yönde çizilen çerçeve de çalışır, Ctrl öncekileri korur */
    icons_pos(0, &x, &y);
    icons_pos(ik, &x2, &y2);
    icons_select_rect(x2 + 60, y2 + 60, x + 20, y + 20, 0);
    int two = icons_selected() == 2 && icons_at(0)->sel && icons_at(ik)->sel;
    icons_select_rect(900, 900, 910, 910, 1);
    int kept = icons_selected() == 2;
    icons_select_rect(900, 900, 910, 910, 0);
    app_check(two && kept && !icons_selected(), "desktop: alan secimi");

    /* Taşıma: yalnızca seçililer; dolu yere bırakılan en yakın boşa oturur; ekrandan çıkmaz */
    icons_select(ia);
    icons_move(2 * IC_W, 0);
    int ca = icons_at(ia)->cell, cb = icons_at(ib)->cell;
    icons_select(ib);
    icons_move((ca / IC_ROWS_MAX - cb / IC_ROWS_MAX) * IC_W, (ca % IC_ROWS_MAX - cb % IC_ROWS_MAX) * IC_H);
    int apart = icons_at(ia)->cell == ca && icons_at(ib)->cell != ca && icons_at(ib)->cell >= 0;
    icons_move(5000, 5000);
    app_check(ca / IC_ROWS_MAX == 2 && apart && icons_at(ib)->cell == 2 * IC_ROWS_MAX + 3, "desktop: suruklenen simge bos hucreye oturur");

    /* Yerler kaydedilir ve geri gelir; bozuk kayıt zarar vermez */
    int save_ok = icons_save(IN("yer.cfg")) == 0;
    icons_arrange();
    int moved = icons_at(ia)->cell != ca;
    icons_sync("/disk/fat0/bin");
    icons_load(p);
    icons_sync(T);
    ia = icons_index("a.txt");
    app_check(save_ok && moved && icons_at(ia)->cell == ca, "desktop: simge yerleri kaydedilip geri yukleniyor");
    int fd = creat(p), bad = 1;
    write(fd, "99 99 a.txt\n-5 x b.png\n\n7\n0 0", 29);
    close(fd);
    icons_sync("/disk/fat0/bin");
    icons_load(p);
    icons_sync(T);
    for (int i = 0; i < icons_count(); i++) bad &= icons_at(i)->cell >= 0;
    app_check(bad, "desktop: bozuk yer dosyasi simge kaybettirmez");

    /* Sığmayan simge gizlenir ama kaybolmaz */
    icons_layout(10, 50, 1, 2);
    icons_arrange();
    int hid = icons_hidden();
    icons_layout(10, 50, 3, 4);
    icons_arrange();
    app_check(hid == icons_count() - 2 && !icons_hidden(), "desktop: sigmayan simge sayiliyor, yer acilinca donuyor");
    int right = icons_near(0, 1, 0), down = icons_near(0, 0, 1);
    app_check(right >= 0 && right != 0 && icons_at(down)->cell == 1 && icons_near(0, -1, 0) == 0, "desktop: ok tuslari komsu simgeye gider");

    /* Ad değiştirme yeri korur; klasöre bırakma taşır, aynı ad varsa ezmez */
    ia = icons_index("a.txt");
    icons_place(ia, 10 + 2 * IC_W + 5, 50 + 5);
    int cell = icons_at(ia)->cell;
    int ren = rename_icon(T, "a.txt", "z.txt") == 0 && icons_sync(T) && icons_index("z.txt") >= 0 &&
              icons_at(icons_index("z.txt"))->cell == cell && cell == 2 * IC_ROWS_MAX;
    app_check(ren && rename_icon(T, "z.txt", "b.png") < 0 && errno == EEXIST, "desktop: yeniden adlandirilan simge yerinde kalir");
    files_create(IN("Klasor/z.txt"));
    icons_select(icons_index("z.txt"));
    icons_at(icons_index("b.png"))->sel = 1;
    app_check(move_selected(IN("Klasor")) == 0 && there(IN("Klasor/z (2).txt")) && there(IN("Klasor/z.txt")) &&
              there(IN("Klasor/b.png")) && !there(IN("z.txt")) && icons_sync(T) && icons_index("b.png") < 0,
              "desktop: klasore birakilan dosyalar tasinir");
    icons_select(0);
    icons_at(icons_index("Klasor"))->sel = 1;
    app_check(delete_selected() == 0 && there("/disk/fat0/bin") && !there(IN("Klasor")), "desktop: secilenler silinir, Disk simgesine dokunulmaz");

    /* Etiket */
    app_check(icons_label("kisa", a, b) == 1 && !strcmp(a, "kisa") && icons_label("Güvenlik duvarı", a, b) == 2 &&
              !strcmp(a, "Güvenlik") && !strcmp(b, "duvarı") && icons_label("cokuzunbirdosyaadivar.html", a, b) == 2 &&
              strlen(a) == IC_LINE && !strcmp(b + strlen(b) - 2, ".."), "desktop: uzun ad iki satira bolunur");

    /* Üst çubuk ve dock: çizim ile tıklama aynı yeri gösterir */
    int32_t w, bx = bar_button(1024, 2, 3, &w);
    int hit = bar_hit(1024, 3, bx + w / 2, 10) == 2 && bar_hit(1024, 2, bx + w / 2, 10) == HIT_NONE;
    bx = bar_button(1024, ZX_WIN_MAX - 1, ZX_WIN_MAX, &w);
    hit = hit && w > 8 && bar_hit(1024, ZX_WIN_MAX, bx + w - 1, 10) == ZX_WIN_MAX - 1;
    app_check(hit && bar_hit(1024, 0, 1010, 10) == HIT_SHUTDOWN && bar_hit(1024, 0, 970, 10) == HIT_RESTART &&
              bar_hit(1024, 0, 830, 10) == HIT_SOUND && bar_hit(1024, 0, 800, 10) == HIT_NET && bar_hit(1024, 0, 755, 10) == HIT_USER &&
              bar_hit(1024, 0, 20, 10) == HIT_LOGO && bar_hit(1024, 0, 20, BAR_H) == HIT_NONE, "desktop: ust cubuk dugmeleri");
    app_check(notify_test() && bar_hit(1024, 0, 130, 10) == HIT_BELL, "desktop: olaylar bildirime cevrilir, liste sinirli, art arda gelende tek ses");
    int apps = 1;
    for (int i = 0; i < dock_count(); i++) {
        snprintf(p, sizeof(p), BIN_DIR "%s", DOCK_APP[i].program);
        apps &= there(p) && there(DOCK_APP[i].icon) && dock_app_of(DOCK_APP[i].program) == i &&
                dock_cell(DOCK_PAD + i * DOCK_CELL) == i;
    }
    app_check(apps && dock_app_of("yok.elf") == -1 && dock_cell(DOCK_PAD - 1) == -1 &&
              dock_cell(DOCK_PAD + dock_count() * DOCK_CELL) == -1, "desktop: dock programlari ve simgeleri diskte");
    app_check(dock_wanted(0, 0, 0, 0) && !dock_wanted(1, 0, 0, 0) && !dock_wanted(1, 0, 1, 0) && dock_wanted(1, 0, 0, 1) &&
              dock_wanted(1, 1, 1, 0) && !dock_wanted(1, 1, 0, 0), "desktop: dock pencerenin onunden cekilir, alt kenarda geri gelir");
    app_check(mix(0x000000, 0xFFFFFF, 0) == 0 && mix(0x102030, 0x102030, 128) <= 0x102030 && mix(0, 0xFFFFFF, 255) >= 0xFEFEFE,
              "desktop: renk karisimi tasmaz");
    struct zx_rect in = { -20, 700, 100, 200 }, off = { 1100, 10, 50, 50 };
    uint32_t dot = 0;
    struct zx_grab bad_grab = { { 0, 0, 5000, 1 }, (uintptr_t)&dot }, kernel_grab = { { 0, 0, 1, 1 }, 0x100000 };
    app_check(shot_clip(&in, 1024, 768) && !in.x && in.w == 80 && in.h == 68 && !shot_clip(&off, 1024, 768) && zwin_grab(&bad_grab) < 0 &&
              zwin_grab(&kernel_grab) < 0, "desktop: ekran goruntusu ekranin disina ve kernel bellegine tasmaz");
    path_home("desktop", p);
    int home = !strncmp(p, "/disk/fat0/users/", 17) && !strcmp(path_name(p), "desktop") && there(p);
    path_home("", p);
    app_check(home && there(p) && !strcmp(path_name(p), getenv("USER") ? getenv("USER") : ""), "desktop: klasor oturumdaki kullanicinindir");
    files_remove(T);
#undef IN
    return g_apptest_fail != 0;
}

/* ── Başlangıç ──────────────────────────────────────────────────────────── */

int main(int argc, char **argv) {
    struct zx_screen_info scr;
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (zwin_get_screen(&scr) < 0) { printf("desktop: no screen: %s\n", strerror(errno)); return 1; }

    int32_t sw = (int32_t)scr.width, sh = (int32_t)scr.height;
    zui_theme_load_cfg(ZUI_THEME_PATH);
    zui_textbox_init(&g_input, 16, 38, 348, 30, tr("Name"));
    zui_button_init(&g_ok, 0, 180, 90, 88, 28, tr("OK"), 1);
    zui_button_init(&g_cancel, 0, 276, 90, 88, 28, tr("Cancel"), 0);
    zui_menu_init(&g_menu);
    g_pop.id = g_dlg.id = -1;

    struct stat wst;
    const char *wall = stat("/disk/fat0/images/wallpaper.jpg", &wst) == 0 ? "/disk/fat0/images/wallpaper.jpg" : "/disk/fat0/images/wallpaper.png";
    if (wall_load(wall, sw, sh) < 0 ||
        zui_win_open(&g_desk, tr("Desktop"), 0, 0, sw, sh, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_DESKTOP) < 0) {
        printf("desktop: cannot open the desktop: %s\n", strerror(errno));
        return 1;
    }
    path_home("desktop", g_dir);
    mkdir(g_dir);
    if (sec_data_dir(g_cfg, sizeof(g_cfg) - 16) == 0) { strcat(g_cfg, "/icons.cfg"); icons_load(g_cfg); }
    else g_cfg[0] = '\0';
    icons_layout(8, BAR_H + 8, (sw - 16) / IC_W, (sh - BAR_H - DOCK_H - 8) / IC_H);
    icons_sync(g_dir);
    wins_refresh();
    if (bar_open(sw) < 0 || dock_open(sw, sh) < 0) {
        printf("desktop: cannot open the bars: %s\n", strerror(errno));
        return 1;
    }
    paint_all();
    zwin_set_visible(g_desk.id, 1);

    int sync_ms = uptime_ms(), wins_ms = 0;
    for (;;) {
        struct zx_event ev;
        int st, pid, r = zui_win_poll(&g_desk, &ev, 25);
        if (r < 0) return 1;                                     /* pencere gitti: giris yeniden başlatır */
        while (r == 1) {
            struct zx_event next;
            r = zui_win_poll(&g_desk, &next, 0);
            /* Arka arkaya gelen fare hareketlerinden yalnızca sonuncusu çizilir */
            if (!(r == 1 && ev.type == ZX_EV_MOUSE_MOVE && next.type == ZX_EV_MOUSE_MOVE)) on_event(&ev);
            ev = next;
        }
        while ((pid = wait_nohang(-1, &st)) > 0) { bar_reaped(pid, st); notify_reaped(pid, st); }
        menu_tick();
        dialog_tick();
        int now = uptime_ms(), changed = 0;
        if (now - wins_ms >= 100) { wins_ms = now; changed = wins_refresh(); }
        bar_tick(changed);
        dock_tick(changed);
        if (g_drag == DRAG_NONE && now - sync_ms >= SYNC_MS) { sync_ms = now; sync(); }
    }
}
