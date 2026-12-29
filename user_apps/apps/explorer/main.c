/* =============================================================================
 * ZeruX OS — Dosya Gezgini (pencere)
 * File: user_apps/apps/explorer/main.c
 * =============================================================================
 * explorer [klasör | dosya]   pencereyi açar; dosyayı önizlemede gösterir
 * explorer test       dosya işlemlerini penceresiz dener (systest çağırır)
 *
 * Klavye: oklar/PgUp/PgDn/Home/End seçer, Enter açar, Backspace üst klasör, F2 yeniden
 * adlandırır, F5 yeniler, Delete siler, Ctrl+C/X/V kopyalar, keser, yapıştırır.
 */
#include "files.h"
#include "lang.h"
#include "disks.h"
#include "view.h"
#include "apptest.h"
#include "errno.h"
#include "string.h"
#include "sysinfo.h"
#include "sys/stat.h"
#include "zui.h"

#define BAR_H    40
#define SIDE_W   164
#define EJECT_X  (SIDE_W - 26)                   /* bellek satırındaki "güvenle çıkar" düğmesi */
#define HEAD_H   24
#define ROW_H    22
#define STATUS_H 26
#define LIST_X   SIDE_W
#define LIST_Y   (BAR_H + HEAD_H)
#define SIZE_W   110                              /* sağ kenardan: boyut ve tür sütunları */
#define TYPE_W   200
#define DBL_MS   500
#define HIST_MAX 32

enum { B_BACK, B_FWD, B_UP, B_REFRESH, B_COUNT };
enum { M_OPEN = 1, M_EDIT, M_COPY, M_CUT, M_PASTE, M_RENAME, M_DELETE, M_PROPS, M_NEWDIR, M_NEWFILE, M_REFRESH, M_EJECT };
enum { DLG_NONE, DLG_NEWDIR, DLG_RENAME, DLG_DELETE, DLG_PROPS, DLG_NEWFILE };

static char g_home[ZX_PATH_MAX], g_desk[ZX_PATH_MAX], g_sub[5][ZX_PATH_MAX];       /* oturumdaki kullanıcının klasörleri */
/* Sol menü: path'i olmayan satır başlıktır. Takılı USB bellekler Diskler grubunun sonunda listelenir */
enum { P_HEAD, P_FOLDER, P_DRIVE };
static const struct { const char *label, *path; int kind; } PLACE[] = {
    { TR_N("Folders"),       0,                    P_HEAD },
    { TR_N("Home folder"),   g_home,               P_FOLDER },
    { TR_N("Desktop"),       g_desk,               P_FOLDER },
    { TR_N("Documents"),     g_sub[0],             P_FOLDER },
    { TR_N("Downloads"),     g_sub[1],             P_FOLDER },
    { TR_N("Pictures"),      g_sub[3],             P_FOLDER },
    { TR_N("Music"),         g_sub[2],             P_FOLDER },
    { TR_N("Videos"),        g_sub[4],             P_FOLDER },
    { TR_N("Drives"),        0,                    P_HEAD },
    { TR_N("System disk"),   "/disk/fat0",         P_DRIVE },
#define USB_ROW 10                               /* USB bellekler buraya girer */
    { TR_N("System"),        0,                    P_HEAD },
    { TR_N("Programs"),      "/disk/fat0/bin",     P_FOLDER },
    { TR_N("Settings"),      "/disk/fat0/cfg",     P_FOLDER },
    { TR_N("Logs"),          "/disk/fat0/var/log", P_FOLDER },
    { TR_N("All files"),     "/",                  P_FOLDER },
};
#define PLACES ((int)(sizeof(PLACE) / sizeof(PLACE[0])))
#define PLACE_H 22
#define SIDE_DISK 100                            /* sol menüde bundan büyük numara: disks_at(n - SIDE_DISK) */
static int  g_usb[USB_DRIVES], g_usbs;              /* takılı USB belleklerin numaraları */
static int  g_disks, g_disk = -1;                /* SATA diskler; g_disk: gösterilen diskin sırası */
static char g_eject[ZX_PATH_MAX];                /* sağ tıklanan bellek */

static zui_window_t  g_win;
static zui_button_t  g_btn[B_COUNT], g_ok, g_cancel;
static zui_textbox_t g_addr, g_input;
static zui_menu_t    g_menu;
static int           g_dlg;
static char g_dir[ZX_PATH_MAX] = "/";
static char g_hist[HIST_MAX][ZX_PATH_MAX];
static int  g_hist_n, g_hist_pos;
static int  g_sel = -1, g_scroll;
static char g_status[160];
static int  g_sort = FILES_BY_NAME, g_desc;      /* başlığa tıklayınca değişir */

/* ── Durum ──────────────────────────────────────────────────────────────── */

static int rows_visible(void) {
    int n = (g_win.surf.h - LIST_Y - STATUS_H) / ROW_H;
    return n < 1 ? 1 : n;
}

static void set_error(const char *what) { snprintf(g_status, sizeof(g_status), "%s: %s", what, strerror(errno)); }

static void show_selected(void) {
    int vis = rows_visible();
    if (g_sel >= 0 && g_sel < g_scroll) g_scroll = g_sel;
    if (g_sel >= g_scroll + vis) g_scroll = g_sel - vis + 1;
}

static void reload(const char *select) {
    if (files_list(g_dir) < 0) set_error(g_dir);
    files_sort(g_sort, g_desc);
    g_sel = select ? files_index(select) : -1;
    show_selected();
}

/* Klasöre geçer; açılamayan klasörde bulunduğu yerde kalır */
static int enter_dir(const char *path) {
    char target[ZX_PATH_MAX];                    /* path, g_hist içinden gelebilir */
    struct stat st;
    strncpy(target, path, sizeof(target));
    if (stat(target, &st) < 0) { set_error(target); return -1; }
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; set_error(target); return -1; }
    strcpy(g_dir, target);
    g_disk = -1;
    zui_textbox_set(&g_addr, g_dir);
    g_scroll = 0;
    g_status[0] = '\0';
    view_close();
    reload(0);
    return 0;
}

static void go(const char *path) {
    if (enter_dir(path) < 0) return;
    if (g_hist_n && !strcmp(g_hist[g_hist_pos], g_dir)) return;
    if (g_hist_n) g_hist_pos++;
    if (g_hist_pos == HIST_MAX) {
        memmove(g_hist[0], g_hist[1], sizeof(g_hist) - sizeof(g_hist[0]));
        g_hist_pos--;
    }
    strcpy(g_hist[g_hist_pos], g_dir);
    g_hist_n = g_hist_pos + 1;
}

static void go_history(int step) {
    int p = g_hist_pos + step;
    if (g_disk >= 0) { g_disk = -1; return; }
    if (view_active()) { view_close(); return; }
    if (p >= 0 && p < g_hist_n && enter_dir(g_hist[p]) == 0) g_hist_pos = p;
}

static void go_up(void) {
    char up[ZX_PATH_MAX], from[EX_NAME_MAX];
    if (g_disk >= 0) { g_disk = -1; return; }
    if (view_active()) { view_close(); return; }
    strncpy(from, path_name(g_dir), sizeof(from));
    path_parent(g_dir, up);
    go(up);
    g_sel = files_index(from);                   /* çıkılan klasör seçili kalsın */
    show_selected();
}

static int selected_path(char *out) { return g_sel < 0 ? -1 : path_join(g_dir, files_at(g_sel)->name, out); }

static void open_selected(void) {
    char path[ZX_PATH_MAX];
    if (selected_path(path) < 0) return;
    const ex_file_t *f = files_at(g_sel);
    if (f->is_dir) { go(path); return; }
    if (files_app(f->name) || path_has_ext(f->name, "elf")) {
        if (files_open(path) < 0) set_error(f->name);
        else snprintf(g_status, sizeof(g_status), tr("%s opened."), f->name);
        return;
    }
    if (view_open(path) < 0) set_error(f->name);
    else snprintf(g_status, sizeof(g_status), tr("%s   (Esc: back to the list)"), f->name);
}

/* ── USB bellekler ──────────────────────────────────────────────────────── */

static void usb_path(int n, char *out) { snprintf(out, ZX_PATH_MAX, "/disk/usb%d", n); }

/* Sol menünün i. satırı: usb >= 0 ise o bellek (SIDE_DISK ve üstü: SATA disk), değilse PLACE sırası; satır yoksa -1 */
static int side_row(int i, int *usb) {
    int extra = g_usbs + g_disks;
    *usb = -1;
    if (i < 0 || i >= PLACES + extra) return -1;
    if (i >= USB_ROW && i < USB_ROW + extra) {
        i -= USB_ROW;
        *usb = i < g_disks ? SIDE_DISK + i : g_usb[i - g_disks];
        return 0;
    }
    return i < USB_ROW ? i : i - extra;
}

/* Takılıp çıkarılanları listeye yansıtır; değişiklik varsa 1 */
static int usb_sync(void) {
    int now[USB_DRIVES], n = usb_drives(now);
    struct stat st;
    if (n == g_usbs && !memcmp(now, g_usb, n * sizeof(now[0]))) return 0;
    memcpy(g_usb, now, sizeof(now));
    g_usbs = n;
    if (stat(g_dir, &st) < 0) {                  /* gösterilen klasör çıkarılan bellekteydi */
        go(g_home);
        strcpy(g_status, tr("USB drive removed."));
    }
    return 1;
}

static void usb_eject(void) {
    char was[ZX_PATH_MAX];
    int n = strlen(g_eject), here = !strncmp(g_dir, g_eject, n) && (!g_dir[n] || g_dir[n] == '/');
    strcpy(was, g_dir);
    if (here) go(g_home);                        /* program orada çalışıyor görünmesin */
    if (umount(g_eject) < 0) {
        int e = errno;
        if (here) go(was);
        errno = e;
        if (e == EBUSY) strcpy(g_status, tr("The drive is in use: close its open files."));
        else            set_error(g_eject);
        return;
    }
    usb_sync();
    strcpy(g_status, tr("You can remove the USB drive."));
}

/* ── Pano ───────────────────────────────────────────────────────────────── */

static void clip_set(int cut) {
    char path[ZX_PATH_MAX + 1];
    if (selected_path(path) < 0) return;
    strcat(path, "\n");
    if (files_clip_set(cut, path) < 0) set_error(tr("Clipboard"));
    else snprintf(g_status, sizeof(g_status), "%s %s.", files_at(g_sel)->name, cut ? tr("cut") : tr("copied"));
}

static int clip_count(void) {
    static char paths[FILES_CLIP_MAX];
    int cut;
    return files_clip_get(&cut, paths, sizeof(paths));
}

static void paste(void) {
    char last[ZX_PATH_MAX] = "";
    int n = files_paste(g_dir, last);
    if (n < 0) set_error(tr("Cannot paste"));
    else if (n) snprintf(g_status, sizeof(g_status), tr("%d items pasted."), n);
    reload(last[0] ? path_name(last) : 0);
}

/* ── İletişim kutusu ────────────────────────────────────────────────────── */

static void dialog_open(int kind) {
    if (kind != DLG_NEWDIR && kind != DLG_NEWFILE && g_sel < 0) return;
    g_dlg = kind;
    zui_textbox_set(&g_input, kind == DLG_RENAME ? files_at(g_sel)->name : kind == DLG_NEWFILE ? "yeni.txt" : "");
    g_input.state = ZUI_STATE_FOCUSED;
    g_ok.label = kind == DLG_DELETE ? tr("Delete") : tr("OK");
    g_ok.state = g_cancel.state = ZUI_STATE_NORMAL;
}

static void dialog_accept(void) {
    char from[ZX_PATH_MAX], to[ZX_PATH_MAX];
    int kind = g_dlg, r = 0;
    g_dlg = DLG_NONE;
    if (kind == DLG_DELETE) {
        if (selected_path(from) < 0) return;
        r = files_remove(from);
        if (r < 0) set_error(tr("Cannot delete"));
        else snprintf(g_status, sizeof(g_status), tr("%s deleted."), path_name(from));
        reload(0);
        return;
    }
    if (kind != DLG_NEWDIR && kind != DLG_NEWFILE && kind != DLG_RENAME) return;
    if (!g_input.text[0] || strchr(g_input.text, '/')) { errno = EINVAL; set_error(tr("Name")); return; }
    r = path_join(g_dir, g_input.text, to);
    if (r == 0 && kind == DLG_NEWDIR) r = mkdir(to);
    if (r == 0 && kind == DLG_NEWFILE) r = files_create(to);
    if (r == 0 && kind == DLG_RENAME) r = selected_path(from) < 0 ? -1 : rename(from, to);
    if (r == 0) snprintf(g_status, sizeof(g_status), tr("%s is ready."), g_input.text);
    else if (errno == ENAMETOOLONG) strcpy(g_status, tr("The name is too long (127 bytes at most)."));
    else set_error(g_input.text);
    reload(g_input.text);
}

static void dialog_draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    static const char *const TITLE[] = { "", TR_N("New folder"), TR_N("Rename"), TR_N("Delete?"), TR_N("Properties"), TR_N("New text file") };
    int32_t w = 360, h = 150, x = (s->w - w) / 2, y = (s->h - h) / 2;
    char line[ZX_PATH_MAX + 32];
    const ex_file_t *f = g_sel >= 0 ? files_at(g_sel) : 0;
    zui_draw_panel(s, x, y, w, h, 1);
    zui_draw_text_over(s, x + 16, y + 12, tr(TITLE[g_dlg]), t->accent_hi);
    g_ok.x = x + w - 200; g_cancel.x = x + w - 104;
    g_ok.y = g_cancel.y = y + h - 40;
    if (g_dlg == DLG_NEWDIR || g_dlg == DLG_NEWFILE || g_dlg == DLG_RENAME) {
        g_input.x = x + 16; g_input.y = y + 48; g_input.w = w - 32;
        zui_textbox_draw(s, &g_input);
    } else if (g_dlg == DLG_DELETE && f) {
        snprintf(line, sizeof(line), "%s%s", f->name, f->is_dir ? tr(" and everything in it") : "");
        zui_draw_text_clipped(s, x + 16, y + 44, w - 32, line, t->text, 0, t->panel);
        zui_draw_text_over(s, x + 16, y + 66, tr("This cannot be undone."), t->warn);
    } else if (f) {
        snprintf(line, sizeof(line), "Ad:    %s", f->name);
        zui_draw_text_clipped(s, x + 16, y + 38, w - 32, line, t->text, 0, t->panel);
        if (f->is_dir) strcpy(line, tr("Type:     Folder"));
        else snprintf(line, sizeof(line), tr("Size:     %u bytes"), f->size);
        zui_draw_text_over(s, x + 16, y + 58, line, t->text);
        snprintf(line, sizeof(line), tr("Location: %s"), g_dir);
        zui_draw_text_clipped(s, x + 16, y + 78, w - 32, line, t->text_dim, 0, t->panel);
    }
    zui_button_draw(s, &g_ok);
    if (g_dlg != DLG_PROPS) zui_button_draw(s, &g_cancel);
}

static int dialog_event(const struct zx_event *ev) {
    int typing = g_dlg == DLG_NEWDIR || g_dlg == DLG_NEWFILE || g_dlg == DLG_RENAME, dirty = 0;
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_ESC)   { g_dlg = DLG_NONE; return 1; }
        if (ev->a == ZX_KEY_ENTER) { dialog_accept(); return 1; }
    }
    if (typing && ev->type == ZX_EV_KEY_DOWN) return zui_textbox_event(&g_input, ev) != 0;
    int r = zui_button_event(&g_ok, ev);
    if (r == 1) { dialog_accept(); return 1; }
    dirty |= r;
    if (g_dlg != DLG_PROPS) {
        r = zui_button_event(&g_cancel, ev);
        if (r == 1) { g_dlg = DLG_NONE; return 1; }
        dirty |= r;
    }
    return dirty != 0;
}

/* ── Sağ tık menüsü ─────────────────────────────────────────────────────── */

static void menu_open(int32_t x, int32_t y) {
    zui_menu_init(&g_menu);
    if (g_sel >= 0) {
        zui_menu_add(&g_menu, M_OPEN, tr("Open"), 0);
        zui_menu_add(&g_menu, M_EDIT, tr("Edit"), files_at(g_sel)->is_dir);
        zui_menu_add_sep(&g_menu);
        zui_menu_add(&g_menu, M_COPY, tr("Copy"), 0);
        zui_menu_add(&g_menu, M_CUT, tr("Cut"), 0);
        zui_menu_add(&g_menu, M_RENAME, tr("Rename"), 0);
        zui_menu_add(&g_menu, M_DELETE, tr("Delete"), 0);
        zui_menu_add_sep(&g_menu);
        zui_menu_add(&g_menu, M_PROPS, tr("Properties"), 0);
    } else {
        zui_menu_add(&g_menu, M_NEWDIR, tr("New folder"), 0);
        zui_menu_add(&g_menu, M_NEWFILE, tr("New text file"), 0);
        zui_menu_add(&g_menu, M_PASTE, tr("Paste"), !clip_count());
        zui_menu_add(&g_menu, M_REFRESH, tr("Refresh"), 0);
    }
    zui_menu_show(&g_menu, x, y, g_win.surf.w, g_win.surf.h);
}

static void command(int id) {
    switch (id) {
        case M_OPEN:    open_selected(); break;
        case M_EDIT: {
            char path[ZX_PATH_MAX];
            if (selected_path(path) < 0 || files_edit(path) < 0) set_error(tr("Editor"));
            break;
        }
        case M_COPY:    clip_set(0); break;
        case M_CUT:     clip_set(1); break;
        case M_PASTE:   paste(); break;
        case M_RENAME:  dialog_open(DLG_RENAME); break;
        case M_DELETE:  dialog_open(DLG_DELETE); break;
        case M_PROPS:   dialog_open(DLG_PROPS); break;
        case M_NEWDIR:  dialog_open(DLG_NEWDIR); break;
        case M_NEWFILE: dialog_open(DLG_NEWFILE); break;
        case M_EJECT:   usb_eject(); break;
        case M_REFRESH: g_status[0] = '\0'; reload(0); break;
        default: break;
    }
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void draw_icon(zui_surface_t *s, int32_t x, int32_t y, const ex_file_t *f, const zui_theme_t *t) {
    if (f->is_dir) {
        zui_fill_rect(s, x, y + 2, 7, 3, t->accent);
        zui_fill_round_rect(s, x, y + 4, 16, 11, 2, t->accent);
        return;
    }
    uint32_t c = path_has_ext(f->name, "ELF") ? t->ok
               : files_app(f->name) ? t->warn : t->text_dim;
    zui_fill_rect(s, x + 2, y + 1, 12, 14, c);
    zui_fill_rect(s, x + 4, y + 5, 8, 1, t->bg);
    zui_fill_rect(s, x + 4, y + 8, 8, 1, t->bg);
    zui_fill_rect(s, x + 4, y + 11, 5, 1, t->bg);
}

/* Sütun başlığı; sıralama bu sütuna göreyse yanında yönü gösteren üçgen */
static void draw_head(zui_surface_t *s, int32_t x, const char *text, int on, const zui_theme_t *t) {
    zui_draw_text_over(s, x, BAR_H + 4, text, on ? t->accent_hi : t->text);
    int32_t ax = x + zui_text_width(text) + 8;
    for (int i = 0; on && i < 4; i++) zui_fill_rect(s, ax + (g_desc ? i : 3 - i), BAR_H + 10 + i, g_desc ? 7 - 2 * i : 1 + 2 * i, 1, t->accent_hi);
}

static void draw_list(zui_surface_t *s, const zui_theme_t *t) {
    int count = files_count(), vis = rows_visible();
    if (g_scroll > count - vis) g_scroll = count - vis;
    if (g_scroll < 0) g_scroll = 0;
    int32_t w = s->w - LIST_X, size_x = s->w - SIZE_W, type_x = s->w - TYPE_W;
    zui_fill_rect(s, LIST_X, BAR_H, w, HEAD_H, t->raised);
    draw_head(s, LIST_X + 34, tr("Name"), g_sort == FILES_BY_NAME, t);
    draw_head(s, type_x, tr("Type"), g_sort == FILES_BY_TYPE, t);
    draw_head(s, size_x, tr("Size"), g_sort == FILES_BY_SIZE, t);
    if (!count) zui_draw_text_over(s, LIST_X + 34, LIST_Y + 12, tr("This folder is empty."), t->text_dim);
    for (int i = 0; i < vis && g_scroll + i < count; i++) {
        const ex_file_t *f = files_at(g_scroll + i);
        int32_t y = LIST_Y + i * ROW_H;
        char size[24];
        int sel = g_scroll + i == g_sel;
        if (sel)        zui_fill_rect(s, LIST_X, y, w - 14, ROW_H, t->title_top);
        else if (i & 1) zui_fill_rect(s, LIST_X, y, w - 14, ROW_H, t->bg_deep);
        draw_icon(s, LIST_X + 10, y + 3, f, t);
        zui_draw_text_clipped(s, LIST_X + 34, y + 3, type_x - LIST_X - 44, f->name, sel ? t->white : t->text, 0, t->bg);
        const char *dot = strrchr(f->name, '.');
        zui_draw_text_clipped(s, type_x, y + 3, size_x - type_x - 8, f->is_dir ? tr("Folder") : dot ? dot + 1 : "-", t->text_dim, 0, t->bg);
        if (f->is_dir)              size[0] = '\0';
        else if (f->size < 10240)   snprintf(size, sizeof(size), "%u B", f->size);
        else                        snprintf(size, sizeof(size), "%u KB", (f->size + 1023) / 1024);
        zui_draw_text_over(s, size_x, y + 3, size, t->text_dim);
    }
    zui_draw_scrollbar(s, s->w - 12, LIST_Y, vis * ROW_H, count, vis, g_scroll);
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    char line[200];
    zui_clear(s, t->bg);

    zui_fill_rect(s, 0, 0, s->w, BAR_H, t->panel);
    for (int i = 0; i < B_COUNT; i++) {
        int off = !view_active() && ((i == B_BACK && g_hist_pos == 0) || (i == B_FWD && g_hist_pos + 1 >= g_hist_n));
        if (off) g_btn[i].state |= ZUI_STATE_DISABLED;
        else     g_btn[i].state &= ~ZUI_STATE_DISABLED;
        zui_button_draw(s, &g_btn[i]);
    }
    g_addr.w = s->w - g_addr.x - 8;
    zui_textbox_draw(s, &g_addr);

    zui_fill_rect(s, 0, BAR_H, SIDE_W, s->h - BAR_H - STATUS_H, t->panel);
    for (int i = 0, usb, k; (k = side_row(i, &usb)) >= 0; i++) {
        int32_t y = BAR_H + 6 + i * PLACE_H;
        char path[ZX_PATH_MAX], label[32];
        if (usb < 0 && PLACE[k].kind == P_HEAD) {
            zui_draw_text_over(s, 10, y + 3, tr(PLACE[k].label), t->text_dim);
            continue;
        }
        if (usb >= SIDE_DISK) { path[0] = '\0'; disks_label(usb - SIDE_DISK, label, sizeof(label)); }
        else if (usb >= 0) { usb_path(usb, path); snprintf(label, sizeof(label), tr("USB drive %d"), usb + 1); }
        else          { strcpy(path, PLACE[k].path); strncpy(label, tr(PLACE[k].label), sizeof(label)); }
        int here = usb >= SIDE_DISK ? g_disk == usb - SIDE_DISK : g_disk < 0 && !strcmp(path, g_dir);
        if (here) zui_fill_round_rect(s, 6, y, SIDE_W - 12, PLACE_H - 2, 4, t->raised);
        uint32_t c = here ? t->accent_hi : t->accent;
        if (usb >= 0 || PLACE[k].kind == P_DRIVE) {
            zui_fill_round_rect(s, 18, y + 5, 14, 10, 2, usb >= SIDE_DISK ? t->text_dim : usb >= 0 ? t->ok : c);
            zui_fill_rect(s, 27, y + 11, 3, 2, t->panel);
        } else {
            zui_fill_rect(s, 18, y + 4, 6, 3, c);
            zui_fill_round_rect(s, 18, y + 6, 14, 9, 2, c);
        }
        int drive = usb >= 0 && usb < SIDE_DISK;
        if (drive) zui_draw_eject(s, EJECT_X, y + 4, t->text_dim);
        zui_draw_text_clipped(s, 38, y + 2, (drive ? EJECT_X - 4 : SIDE_W - 8) - 38, label, here ? t->white : t->text, 0, t->panel);
    }
    zui_fill_rect(s, SIDE_W - 1, BAR_H, 1, s->h - BAR_H - STATUS_H, t->border);

    if (g_disk >= 0)        disks_draw(s, g_disk, LIST_X, BAR_H, s->w - LIST_X, s->h - BAR_H - STATUS_H);
    else if (view_active()) view_draw(s, LIST_X, BAR_H, s->w - LIST_X, s->h - BAR_H - STATUS_H);
    else               draw_list(s, t);

    int32_t fy = s->h - STATUS_H;
    zui_fill_rect(s, 0, fy, s->w, STATUS_H, t->panel);
    zui_fill_rect(s, 0, fy, s->w, 1, t->border);
    if (g_disk >= 0) snprintf(line, sizeof(line), tr("Partitions: %d"), disks_at(g_disk)->parts);
    else if (g_status[0]) strncpy(line, g_status, sizeof(line));
    else snprintf(line, sizeof(line), tr("Items: %d%s"), files_count(), files_count() == EX_MAX_FILES ? tr(" (first 512 shown)") : "");
    zui_draw_text_clipped(s, 10, fy + 5, s->w - 20, line, t->text_dim, 0, t->panel);

    zui_menu_draw(s, &g_menu);
    if (g_dlg) dialog_draw(s);
    zui_win_present(&g_win);
}

/* ── Olaylar ────────────────────────────────────────────────────────────── */

static int on_key(const struct zx_event *ev) {
    int vis = rows_visible(), n = files_count(), to = g_sel;
    if (g_disk >= 0) {
        if (ev->a != ZX_KEY_ESC && ev->a != ZX_KEY_BACKSPACE) return 0;
        g_disk = -1;
        return 1;
    }
    if (view_active()) {
        if (ev->a == ZX_KEY_ESC || ev->a == ZX_KEY_BACKSPACE) { view_close(); g_status[0] = '\0'; return 1; }
        if (ev->a == ZX_KEY_UP)   { view_scroll(-1); return 1; }
        if (ev->a == ZX_KEY_DOWN) { view_scroll(1); return 1; }
        if (ev->a == ZX_KEY_PGUP) { view_scroll(-20); return 1; }
        if (ev->a == ZX_KEY_PGDN) { view_scroll(20); return 1; }
        return 0;
    }
    if (ev->mods & ZX_MOD_CTRL) {
        int c = tolower(ev->a);
        if (c == 'c') command(M_COPY);
        else if (c == 'x') command(M_CUT);
        else if (c == 'v') command(M_PASTE);
        else return 0;
        return 1;
    }
    switch (ev->a) {
        case ZX_KEY_ENTER:     open_selected(); return 1;
        case ZX_KEY_BACKSPACE: go_up(); return 1;
        case ZX_KEY_F2:        command(M_RENAME); return 1;
        case ZX_KEY_F5:        command(M_REFRESH); return 1;
        case ZX_KEY_DELETE:    command(M_DELETE); return 1;
        case ZX_KEY_UP:        to--; break;
        case ZX_KEY_DOWN:      to++; break;
        case ZX_KEY_PGUP:      to -= vis; break;
        case ZX_KEY_PGDN:      to += vis; break;
        case ZX_KEY_HOME:      to = 0; break;
        case ZX_KEY_END:       to = n - 1; break;
        default: return 0;
    }
    if (!n) return 0;
    g_sel = to < 0 ? 0 : to >= n ? n - 1 : to;
    show_selected();
    return 1;
}

/* Aynı başlığa ikinci tık yönü çevirir; seçili dosya seçili kalır */
static void sort_click(int32_t x) {
    int key = x >= g_win.surf.w - SIZE_W ? FILES_BY_SIZE : x >= g_win.surf.w - TYPE_W ? FILES_BY_TYPE : FILES_BY_NAME;
    char was[EX_NAME_MAX] = "";
    if (g_sel >= 0) strcpy(was, files_at(g_sel)->name);
    g_desc = key == g_sort ? !g_desc : 0;
    g_sort = key;
    files_sort(g_sort, g_desc);
    g_sel = was[0] ? files_index(was) : -1;
    show_selected();
}

static int on_mouse_down(const struct zx_event *ev) {
    static int last_ms, last_sel = -1;
    if (ev->y < BAR_H || ev->y >= g_win.surf.h - STATUS_H) return 0;
    if (ev->x < SIDE_W) {
        int usb, k = ev->y < BAR_H + 6 ? -1 : side_row((ev->y - BAR_H - 6) / PLACE_H, &usb);
        if (k < 0) return 0;
        if (usb < 0) {
            if (PLACE[k].kind == P_HEAD) return 0;
            if (ev->a == ZX_BTN_LEFT) go(PLACE[k].path);
            return 1;
        }
        if (usb >= SIDE_DISK) { view_close(); g_disk = usb - SIDE_DISK; return 1; }
        usb_path(usb, g_eject);
        if (ev->a == ZX_BTN_LEFT) { if (ev->x >= EJECT_X - 4) usb_eject(); else go(g_eject); }
        if (ev->a == ZX_BTN_RIGHT) {
            zui_menu_init(&g_menu);
            zui_menu_add(&g_menu, M_EJECT, tr("Eject safely"), 0);
            zui_menu_show(&g_menu, ev->x, ev->y, g_win.surf.w, g_win.surf.h);
        }
        return 1;
    }
    if (g_disk >= 0 || view_active()) return 0;
    if (ev->y < LIST_Y) {
        if (ev->a == ZX_BTN_LEFT) sort_click(ev->x);
        return 1;
    }
    int i = g_scroll + (ev->y - LIST_Y) / ROW_H;
    g_sel = i < files_count() ? i : -1;
    if (ev->a == ZX_BTN_RIGHT) { menu_open(ev->x, ev->y); return 1; }
    int now = uptime_ms(), twice = g_sel >= 0 && g_sel == last_sel && now - last_ms <= DBL_MS;
    last_ms = now;
    last_sel = twice ? -1 : g_sel;               /* üçüncü tık yeni bir çift tık sayılmasın */
    if (twice) open_selected();
    return 1;
}

static int on_event(const struct zx_event *ev) {
    if (ev->type == ZX_EV_RESIZE) { zui_win_remap(&g_win); return 1; }
    if (g_dlg) return dialog_event(ev);
    if (g_menu.open) {
        int id = zui_menu_event(&g_menu, ev);
        if (id > 0) command(id);
        return id != 0;
    }
    if (ev->type == ZX_EV_MOUSE_WHEEL) {
        int step = ev->a > 0 ? -3 : 3;
        if (view_active()) view_scroll(step);
        else g_scroll += step;
        return 1;
    }
    int dirty = 0, r = zui_textbox_event(&g_addr, ev);
    if (r == 2) {
        g_addr.state &= ~ZUI_STATE_FOCUSED;
        go(g_addr.text);
        return 1;
    }
    if (ev->type == ZX_EV_KEY_DOWN) return (g_addr.state & ZUI_STATE_FOCUSED) ? r : on_key(ev);
    dirty |= r;
    for (int i = 0; i < B_COUNT; i++) {
        r = zui_button_event(&g_btn[i], ev);
        g_btn[i].state &= ~ZUI_STATE_FOCUSED;    /* klavye listenindir */
        if (r == 1 && i == B_BACK)    go_history(-1);
        if (r == 1 && i == B_FWD)     go_history(1);
        if (r == 1 && i == B_UP)      go_up();
        if (r == 1 && i == B_REFRESH) command(M_REFRESH);
        dirty |= r;
    }
    if (ev->type == ZX_EV_MOUSE_DOWN) dirty |= on_mouse_down(ev);
    return dirty != 0;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

#define T "/disk/fat0/extest"

static int put(const char *path, const char *text) {
    int fd = creat(path), n = strlen(text);
    if (fd < 0) return -1;
    int w = write(fd, text, n);
    close(fd);
    return w == n ? 0 : -1;
}

static int has(const char *path, const char *text) {
    char b[64];
    int fd = open(path, O_RDONLY), n = fd < 0 ? -1 : read(fd, b, sizeof(b) - 1);
    if (fd >= 0) close(fd);
    if (n < 0) return 0;
    b[n] = '\0';
    return !strcmp(b, text);
}

static int missing(const char *path) { struct stat st; return stat(path, &st) < 0; }

static int self_test(void) {
    char p[ZX_PATH_MAX];
    if (!missing(T)) files_remove(T);
    app_check(mkdir(T) == 0 && mkdir(T "/ZKLASOR") == 0 && put(T "/a.txt", "bir") == 0 && put(T "/ZKLASOR/b.txt", "iki") == 0,
              "explorer: test dosyalari olusturuldu");
    app_check(files_list(T) == 2 && files_at(0)->is_dir && !strcmp(files_at(1)->name, "a.txt") && files_at(1)->size == 3,
              "explorer: liste klasorleri one aliyor, boyut dogru");
    put(T "/b.md", "uzun metin");
    put(T "/c.txt", "");
    files_list(T);
    files_sort(FILES_BY_SIZE, 1);
    int by_size = files_at(0)->is_dir && !strcmp(files_at(1)->name, "b.md") && !strcmp(files_at(3)->name, "c.txt");
    files_sort(FILES_BY_TYPE, 0);
    int by_type = files_at(0)->is_dir && !strcmp(files_at(1)->name, "b.md") && !strcmp(files_at(2)->name, "a.txt");
    files_sort(FILES_BY_NAME, 1);
    app_check(by_size && by_type && files_at(0)->is_dir && !strcmp(files_at(1)->name, "c.txt") && !strcmp(files_at(3)->name, "a.txt"),
              "explorer: ada, ture ve boyuta gore siralama; klasorler hep onde");
    files_remove(T "/b.md");
    files_remove(T "/c.txt");
    static char list[] = "disk\tata0\t476940\tSSD 500\t\npart\t50\tNTFS\npart\t124928\text2/3/4\npart\t9\t-\n"
                         "disk\tata1\t33\tQEMU\tsystem\npart\t32\tFAT32\ndisk\tsata2\t8\t\t\ndisk\tyarim";
    char name[32];
    int parsed = disks_parse(list) == 2 && disks_at(0)->parts == 3 && !strcmp(disks_at(0)->model, "SSD 500") && disks_at(0)->part[1].mb == 124928 &&
              !strcmp(disks_at(0)->part[1].fs, "ext2/3/4") && !strcmp(disks_at(1)->name, "sata2") && !disks_at(1)->parts && !disks_at(2);
    if (parsed) disks_label(0, name, sizeof(name));
    app_check(parsed && strstr(name, "466 GB"), "explorer: SATA diskler ve bolumleri, sistem diski ayrica listelenmez");
    app_check(!missing("/live/disks") && disks_load() >= 0, "explorer: disk listesi okunuyor");
    int usb, rows = 0, ok = 1, had = g_usbs, first = g_usb[0], disks = g_disks;
    g_disks = 0;
    g_usbs = 1;
    g_usb[0] = 2;
    for (int k; (k = side_row(rows, &usb)) >= 0; rows++) ok &= (usb == 2) == (rows == USB_ROW) && (usb >= 0 || !PLACE[k].path == (PLACE[k].kind == P_HEAD));
    app_check(ok && rows == PLACES + 1 && side_row(-1, &usb) < 0 && PLACE[side_row(USB_ROW + 1, &usb)].kind == P_HEAD,
              "explorer: sol menude USB bellek Diskler grubunda");
    g_disks = 2;
    app_check(side_row(USB_ROW, &usb) == 0 && usb == SIDE_DISK && side_row(USB_ROW + 2, &usb) == 0 && usb == 2 && side_row(USB_ROW + 3, &usb) == USB_ROW,
              "explorer: SATA diskler USB belleklerin ustunde");
    g_disks = disks;
    g_usbs = had;
    g_usb[0] = first;
    app_check(files_copy(T "/ZKLASOR", T "/KOPYA") == 0 && has(T "/KOPYA/b.txt", "iki") && has(T "/ZKLASOR/b.txt", "iki"),
              "explorer: klasor icindekilerle kopyalandi");
    app_check(files_copy(T "/ZKLASOR", T "/ZKLASOR/IC") < 0 && errno == EINVAL && files_copy(T "/a.txt", T "/KOPYA/b.txt") < 0 &&
              errno == EEXIST && has(T "/KOPYA/b.txt", "iki"), "explorer: kendi icine ve var olanin ustune kopyalanmaz");
    app_check(files_move(T "/a.txt", T "/KOPYA/c.txt") == 0 && missing(T "/a.txt") && has(T "/KOPYA/c.txt", "bir"),
              "explorer: dosya tasindi");
    app_check(files_move(T "/KOPYA", T "/ZKLASOR/KOPYA") == 0 && has(T "/ZKLASOR/KOPYA/c.txt", "bir") &&
              files_move(T "/ZKLASOR", T "/ZKLASOR/KOPYA/X") < 0, "explorer: klasor tasindi, kendi altina tasinmaz");
    app_check(files_free_name(T "/ZKLASOR", "b.txt", p) == 0 && !strcmp(path_name(p), "b (2).txt"), "explorer: dolu ad icin yeni ad bulunuyor");
    app_check(files_copy("/live/version", T "/v.txt") == 0 && files_copy("/wire/zero", T "/Z") < 0,
              "explorer: /live dosyasi kopyalanir, aygit kopyalanmaz");
    app_check(view_open(T "/ZKLASOR/b.txt") == 0 && view_active(), "explorer: metin onizleme aciliyor");
    view_close();
    app_check(files_app("logo.png") && files_app("a.bmp") && !files_app("a.bin") && !missing(files_app("logo.png")) &&
              !strcmp(files_app("index.html"), files_app("A.HTM")) && !missing(files_app("index.html")) &&
              !missing(files_app("a.MP3")) && !missing(files_app("a.avi")) && strcmp(files_app("a.avi"), files_app("a.MP3")) && !strcmp(files_app("a.MP3"), files_app("b.wav")),
              "explorer: resimler Resim Goruntuleyici'ye, sesler Muzik'e, sayfalar Aurora'ya yonleniyor");
    app_check(files_create(T "/bos.txt") == 0 && has(T "/bos.txt", "") && files_create(T "/bos.txt") < 0 && errno == EEXIST,
              "explorer: yeni dosya olusur, var olan silinmez");

    /* Pano: iki yol kopyala, sonra kes; panoda bozuk satır varsa atlanır */
    static char clip[FILES_CLIP_MAX];
    int cut = 1;
    mkdir(T "/HEDEF");
    int two = files_clip_set(0, T "/v.txt\n" T "/bos.txt\n") == 0 && files_clip_get(&cut, clip, sizeof(clip)) == 2 && !cut;
    app_check(two && files_paste(T "/HEDEF", p) == 2 && !missing(T "/HEDEF/v.txt") && !missing(T "/v.txt") &&
              files_paste(T "/HEDEF", p) == 2 && !missing(T "/HEDEF/v (2).txt"), "explorer: pano kopyalar, iki kez yapistirilabilir");
    app_check(files_clip_set(1, "goreli\n" T "/bos.txt\n") == 0 && files_paste(T "/HEDEF", p) == 1 && missing(T "/bos.txt") &&
              files_paste(T "/HEDEF", p) == 0, "explorer: kesilen dosya tasinir, pano bosalir");
    go(T);
    go(T "/ZKLASOR");
    go_history(-1);
    int back = !strcmp(g_dir, T);
    go_history(1);
    app_check(back && !strcmp(g_dir, T "/ZKLASOR"), "explorer: geri ve ileri");
    app_check(files_remove(T) == 0 && missing(T), "explorer: klasor icindekilerle silindi");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    static const char *const LABEL[B_COUNT] = { "<", ">", TR_N("Up"), TR_N("Refresh") };
    static const int32_t WIDTH[B_COUNT] = { 28, 28, 44, 68 };
    int32_t x = 8;
    for (int i = 0; i < B_COUNT; i++) {
        zui_button_init(&g_btn[i], i, x, 6, WIDTH[i], 28, tr(LABEL[i]), 0);
        x += WIDTH[i] + 6;
    }
    zui_textbox_init(&g_addr, x + 2, 6, 100, 28, tr("Address"));
    zui_textbox_init(&g_input, 0, 0, 100, 30, tr("Name"));
    zui_button_init(&g_ok, 0, 0, 0, 88, 28, tr("OK"), 1);
    zui_button_init(&g_cancel, 0, 0, 0, 88, 28, tr("Cancel"), 0);
    zui_menu_init(&g_menu);

    path_home("", g_home);
    path_home("desktop", g_desk);
    static const char *const SUB[] = { "documents", "downloads", "music", "pictures", "videos" };
    for (int i = 0; i < 5; i++) path_home(SUB[i], g_sub[i]);
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_win_open(&g_win, tr("File Explorer"), ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 680, 460, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("explorer: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 480, 440);
    struct stat st;
    if (argc > 1 && stat(argv[1], &st) == 0 && !S_ISDIR(st.st_mode)) {      /* dosya: klasöründe seç ve göster */
        char dir[ZX_PATH_MAX];
        path_parent(argv[1], dir);
        go(dir);
        g_sel = files_index(path_name(argv[1]));
        show_selected();
        if (view_open(argv[1]) == 0) snprintf(g_status, sizeof(g_status), tr("%s   (Esc: back to the list)"), path_name(argv[1]));
    } else {
        go(argc > 1 ? argv[1] : g_home);
        if (!g_hist_n) go("/disk/fat0");
    }
    if (!g_hist_n) go("/");
    usb_sync();
    g_disks = disks_load();
    draw();

    for (;;) {
        struct zx_event ev;
        int r = zui_win_poll(&g_win, &ev, 500), dirty = 0, st;
        while (wait_nohang(-1, &st) > 0) { }     /* başlatılıp biten programları topla */
        if (r < 0) break;
        for (; r == 1; r = zui_win_poll(&g_win, &ev, 0)) {       /* biriken olaylar tek çizimde */
            if (ev.type == ZX_EV_CLOSE) { zui_win_close(&g_win); return 0; }
            dirty |= on_event(&ev);
        }
        dirty |= usb_sync();
        if (dirty) draw();
    }
    zui_win_close(&g_win);
    return 0;
}
