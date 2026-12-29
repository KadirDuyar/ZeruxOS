/* =============================================================================
 * ZeruX OS — Aurora web tarayıcısı
 * File: user_apps/apps/aurora/main.c
 * =============================================================================
 * aurora [adres | /disk/fat0/sayfa.htm]
 * aurora test       penceresiz denetim (systest çağırır)
 *
 * F5 yenile, Ctrl+L adres, Alt+Sol/Sağ geçmiş, ok/PgUp/PgDn/Home/End/boşluk kaydırma.
 * HTTPS, CSS ve JavaScript yoktur. Resim: 8 bit PNG, 24/32 bit BMP.
 * Sayfa olmayan dosyaya (zip, mp3, resim...) giden bağlantı, kullanıcının downloads klasörüne iner.
 */
#include "apptest.h"
#include "dom.h"
#include "errno.h"
#include "fetch.h"
#include "files.h"
#include "lang.h"
#include "layout.h"
#include "net.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "sys/stat.h"

#define APP_NAME  "Aurora"             /* masaüstü simgeyi pencere başlığının sonundan tanır */
#define HOME_URL  "about:home"
#define DISK      "/disk/fat0"
#define BAR_H     40
#define STATUS_H  24
#define SCROLL_W  12
#define STEP      48
#define HIST_MAX  32
#define IMGS_MAX  24                   /* sayfa başına indirilen resim */

enum { B_BACK, B_FWD, B_LOAD, B_HOME, B_COUNT };
enum { GO_NEW, GO_RELOAD, GO_HISTORY };
enum { JOB_NONE, JOB_PAGE, JOB_IMAGE };

static zui_window_t  g_win;
static zui_button_t  g_btn[B_COUNT];
static zui_textbox_t g_addr;
static dom_doc_t    *g_doc;
static layout_t      g_lay;
static char          g_url[URL_MAX];
static char          g_msg[96];
static int32_t       g_scroll, g_laid_w;
static int           g_bar_drag;
static const dom_node_t *g_hover;

static struct { char url[URL_MAX]; int32_t scroll; } g_hist[HIST_MAX];
static int g_hist_n, g_hist_i = -1;

static int         g_job, g_how, g_target;     /* süren indirme; GO_* ve geçmişteki hedef */
static dom_node_t *g_img_node;
static int         g_imgs;

static int  g_save_pid = -1;                   /* dosyayı indiren wget */
static char g_save_path[ZX_PATH_MAX];

/* ── Görünüm ────────────────────────────────────────────────────────────── */

static int32_t view_w(void) { int32_t w = g_win.surf.w - SCROLL_W; return w < 1 ? 1 : w; }
static int32_t view_h(void) { int32_t h = g_win.surf.h - BAR_H - STATUS_H; return h < 1 ? 1 : h; }

static void scroll_to(int32_t y) {
    int32_t max = g_lay.height - view_h();
    if (y > max) y = max;
    g_scroll = y < 0 ? 0 : y;
}

static void relayout(void) {
    g_laid_w = view_w();
    layout_build(&g_lay, g_doc, g_laid_w);
    scroll_to(g_scroll);
}

/* ── Sayfa ──────────────────────────────────────────────────────────────── */

static void addr_show(void) { if (!(g_addr.state & ZUI_STATE_FOCUSED)) zui_textbox_set(&g_addr, g_url); }

static void remember(const char *url, int how) {
    if (g_hist_i >= 0) g_hist[g_hist_i].scroll = g_scroll;
    if (how == GO_NEW && g_hist_i >= 0 && !strcmp(g_hist[g_hist_i].url, url)) how = GO_RELOAD;
    if (how == GO_HISTORY) g_hist_i = g_target;
    if (how == GO_NEW || g_hist_i < 0) {
        if (g_hist_i == HIST_MAX - 1) memmove(&g_hist[0], &g_hist[1], sizeof(g_hist[0]) * (HIST_MAX - 1));
        else g_hist_i++;
        g_hist_n = g_hist_i + 1;
        g_hist[g_hist_i].scroll = 0;
    }
    strcpy(g_hist[g_hist_i].url, url);
}

/* Yeni belgeyi gösterir; doc'un sahibi olur */
static void show(dom_doc_t *doc, const char *url) {
    char title[ZX_WIN_TITLE_MAX];
    remember(url, g_how);
    layout_free(&g_lay);
    g_hover = 0;
    dom_free(g_doc);
    g_doc = doc;
    g_imgs = 0;
    strcpy(g_url, url);
    addr_show();
    g_scroll = g_hist[g_hist_i].scroll;
    relayout();
    if (!g_win.surf.pixels) return;
    if (doc && doc->title[0]) {
        /* " - Aurora" eki kesilmesin (masaüstü pencereyi ondan tanır), harf ortadan bölünmesin */
        const char *end = doc->title;
        while (*end) {
            const char *q = end;
            zui_utf8_next(&q);
            if (q - doc->title > ZX_WIN_TITLE_MAX - 12) break;
            end = q;
        }
        int n = (int)(end - doc->title);
        memcpy(title, doc->title, (size_t)n);
        snprintf(title + n, (int)sizeof(title) - n, " - %s", APP_NAME);
    } else strcpy(title, APP_NAME);
    zwin_set_title(g_win.id, title);
}

/* Kendi ürettiğimiz sayfalardaki yabancı metin: < > & etkisizleşir */
static void escape(const char *s, char *out, int cap) {
    int n = 0;
    for (; *s && n < cap - 6; s++) {
        if (*s == '<') n += snprintf(out + n, cap - n, "&lt;");
        else if (*s == '&') n += snprintf(out + n, cap - n, "&amp;");
        else out[n++] = *s;
    }
    out[n] = '\0';
}

static void show_error(const char *url, const char *title, const char *why) {
    static char page[2 * URL_MAX + 512], safe[2 * URL_MAX];
    escape(url, safe, sizeof(safe));
    int n = snprintf(page, sizeof(page), "<title>%s</title><h1>%s</h1><p>%s</p><p><code>%s</code></p>"
                     "<p>%s</p>", title, title, why, safe, tr("Press F5 to reload."));
    show(html_parse(page, (uint32_t)n), url);
    snprintf(g_msg, sizeof(g_msg), "%s", title);
}

static const char *net_reason(int e) {
    switch (e) {
        case ENOENT:          return tr("Server name not found. Check the address.");
        case ECONNREFUSED:    return tr("The server refused the connection.");
        case ETIMEDOUT:       return tr("The server did not respond (timed out).");
        case EPROTONOSUPPORT: return tr("HTTPS is not supported yet; only http:// pages can be opened.");
        case EINVAL:          return tr("Invalid address.");
        case EPROTO:          return tr("The server's response is damaged or incomplete.");
        default:              return strerror(e);
    }
}

static int has_ext(const char *url, const char *ext) {
    const char *end = strchr(url, '?');
    int n = end ? (int)(end - url) : strlen(url), k = strlen(ext);
    if (n <= k || url[n - k - 1] != '.') return 0;
    for (int i = 0; i < k; i++) if (toupper((unsigned char)url[n - k + i]) != ext[i]) return 0;
    return 1;
}

static void show_body(const char *url, const char *body, int len) {
    for (int i = 0; i < len && i < 512; i++)
        if (!body[i]) { show_error(url, tr("Cannot display"), tr("This file is not a web page or text.")); return; }
    int text = has_ext(url, "TXT") || has_ext(url, "CFG") || has_ext(url, "LOG") || has_ext(url, "MD");
    dom_doc_t *d = text ? html_from_text(body, (uint32_t)len) : html_parse(body, (uint32_t)len);
    if (!d) { show_error(url, tr("Cannot open page"), strerror(ENOMEM)); return; }
    g_msg[0] = '\0';
    show(d, url);
}

/* Adresin dosya yolu: '?' ve sonrası dışarıda */
static void disk_path(const char *url, char *path) {
    int i = 0;
    for (; url[i] && url[i] != '?' && i < ZX_PATH_MAX - 1; i++) path[i] = url[i];
    path[i] = '\0';
}

static void open_local(const char *url) {
    char path[ZX_PATH_MAX];
    struct stat st;
    disk_path(url, path);
    int fd = open(path, O_RDONLY), n = 0, r = 0;
    if (fd < 0 || fstat(fd, &st) < 0) { r = errno; if (fd >= 0) close(fd); show_error(url, tr("Cannot open file"), strerror(r)); return; }
    char *buf = 0;
    if (S_ISDIR(st.st_mode)) errno = EISDIR;
    else if (st.st_size > FETCH_MAX) errno = ERANGE;
    else buf = malloc((size_t)st.st_size + 1);
    if (!buf) { r = errno; close(fd); show_error(url, tr("Cannot open file"), strerror(r)); return; }
    while (n < (int)st.st_size && (r = read(fd, buf + n, (int)st.st_size - n)) > 0) n += r;
    close(fd);
    show_body(url, buf, n);
    free(buf);
}

static void open_home(void) {
    const char *home = tr(
        "<title>Start</title><h1>Aurora</h1><p>The ZeruX web browser. Type an address in the address bar and press Enter.</p>"
        "<ul><li><a href=\"/index.html\">Feature test page</a> (from the disk)<li><a href=\"/notes.txt\">notes.txt</a> (plain text)"
        "<li><a href=\"http://example.com/\">example.com</a> (needs an internet connection)</ul>"
        "<h3>Shortcuts</h3><table><tr><th>Key</th><th>Action</th></tr><tr><td>Ctrl+L</td><td>Address bar</td></tr>"
        "<tr><td>F5</td><td>Reload</td></tr><tr><td>Alt+Left, Alt+Right</td><td>Back, forward</td></tr>"
        "<tr><td>Esc</td><td>Stop loading</td></tr></table>"
        "<p><small>HTTPS, CSS and JavaScript are not supported.</small></p>");
    g_msg[0] = '\0';
    show(html_parse(home, strlen(home)), HOME_URL);
}

static void stop(void) {
    if (g_job == JOB_NONE) return;
    fetch_cancel();
    if (g_job == JOB_IMAGE) g_imgs = IMGS_MAX;      /* kalan resimler de istenmesin */
    g_job = JOB_NONE;
    snprintf(g_msg, sizeof(g_msg), tr("Stopped."));
}

/* ── Dosya indirme ──────────────────────────────────────────────────────── */

static int is_download(const char *url) {
    static const char *const EXT[] = { "ZIP", "GZ", "TAR", "XZ", "7Z", "ISO", "IMG", "BIN", "ELF", "EXE", "PDF",
                                       "MP3", "WAV", "MP4", "PNG", "JPG", "JPEG", "BMP", "GIF" };
    for (unsigned i = 0; i < sizeof(EXT) / sizeof(EXT[0]); i++) if (has_ext(url, EXT[i])) return 1;
    return 0;
}

static void save_start(const char *url) {
    char dir[ZX_PATH_MAX], name[ZX_NAME_MAX];
    if (g_save_pid > 0) { snprintf(g_msg, sizeof(g_msg), tr("Another file is still being downloaded.")); return; }
    const char *end = strchr(url, '?'), *s = end ? end : url + strlen(url);
    end = s;
    while (s > url && s[-1] != '/') s--;
    int n = 0;
    for (; s < end && n < 100; s++) name[n++] = (unsigned char)*s <= ' ' || strchr("\"*:<>|\\", *s) ? '_' : *s;
    name[n] = '\0';
    path_home("downloads", dir);
    mkdir(dir);
    /* Dosyayı Aurora açar: başlattığı wget'in diske yazma yetkisi yoktur, açık dosyaya yazar */
    int fd = files_free_name(dir, name, g_save_path) == 0 ? creat(g_save_path) : -1, out = fd >= 0 ? dup(STDOUT) : -1;
    if (out >= 0) {
        const char *av[] = { "wget", url, "-", 0 };
        if (dup2(fd, STDOUT) >= 0) g_save_pid = spawnvp("wget", av);
        dup2(out, STDOUT);
        close(out);
    }
    if (fd >= 0) close(fd);
    if (fd >= 0 && g_save_pid <= 0) unlink(g_save_path);
    if (g_save_pid > 0) snprintf(g_msg, sizeof(g_msg), tr("Downloading: %s"), path_name(g_save_path));
    else snprintf(g_msg, sizeof(g_msg), tr("Cannot download: %s"), strerror(errno));
}

/* 1 = indirme bitti, durum satırı değişti */
static int save_poll(void) {
    int st = -1;
    if (g_save_pid <= 0 || wait_nohang(g_save_pid, &st) == 0) return 0;
    g_save_pid = -1;
    if (st) unlink(g_save_path);
    snprintf(g_msg, sizeof(g_msg), st == 0 ? tr("Saved to the downloads folder: %s") : tr("Could not download: %s"), path_name(g_save_path));
    return 1;
}

static void go(const char *url, int how) {
    char to[URL_MAX];                              /* url, g_url ya da geçmiş kaydının kendisi olabilir */
    strncpy(to, url, URL_MAX);
    if (how == GO_NEW && !strncmp(to, "http://", 7) && is_download(to)) { save_start(to); return; }
    stop();
    g_msg[0] = '\0';
    g_how = how;
    if (!strncmp(to, "about:", 6)) open_home();
    else if (url_is_local(to)) open_local(to);
    else if (fetch_start(to) == 0) g_job = JOB_PAGE;
    else show_error(to, tr("Cannot open page"), strerror(errno));
}

static void go_history(int step) {
    int i = g_hist_i + step;
    if (i < 0 || i >= g_hist_n) return;
    g_target = i;
    go(g_hist[i].url, GO_HISTORY);
}

static void go_link(const dom_node_t *a) {
    char to[URL_MAX];
    if (a->attr[0] == '#') return;
    if (url_resolve(g_url, a->attr, to) < 0) snprintf(g_msg, sizeof(g_msg), tr("This link cannot be opened."));
    else go(to, GO_NEW);
}

/* ── Resimler ───────────────────────────────────────────────────────────── */

/* Sıradaki resmi yükler ya da indirmeye başlar. 1 = yerleşim değişti */
static int next_image(void) {
    int changed = 0;
    for (int i = 0; g_doc && g_job == JOB_NONE && i < g_doc->count && g_imgs < IMGS_MAX; i++) {
        dom_node_t *n = &g_doc->node[i];
        char url[URL_MAX], path[ZX_PATH_MAX];
        if (n->tag != T_IMG || n->img_tried) continue;
        n->img_tried = 1;
        if (!n->attr[0]) continue;
        int k = 0;
        while (k < i && !(g_doc->node[k].tag == T_IMG && !strcmp(g_doc->node[k].attr, n->attr))) k++;
        if (k < i) {                               /* aynı resim ikinci kez indirilmez */
            n->img = g_doc->node[k].img;
            n->img_shared = 1;
            changed |= n->img != 0;
            continue;
        }
        if (url_resolve(g_url, n->attr, url) < 0) continue;
        g_imgs++;
        if (url_is_local(url)) {
            disk_path(url, path);
            n->img = zui_image_load(path);
            changed |= n->img != 0;
        } else if (fetch_start(url) == 0) {
            g_job = JOB_IMAGE;
            g_img_node = n;
        }
    }
    if (changed) relayout();
    return changed;
}

/* ── Süren iş ───────────────────────────────────────────────────────────── */

static int work(void) {
    if (g_job != JOB_NONE) {
        static int last;
        if (!fetch_pump()) {
            int k = fetch_received() / 4096, moved = k != last;
            last = k;
            return moved;
        }
        int job = g_job, e = fetch_error(), st = fetch_status(), len;
        const char *body = fetch_body(&len);
        g_job = JOB_NONE;
        if (job == JOB_IMAGE) {
            if (!e && st >= 200 && st < 300) g_img_node->img = zui_image_load_mem((const uint8_t *)body, (uint32_t)len);
            if (g_img_node->img) relayout();
        } else if (st >= 300) {
            char why[64];
            snprintf(why, sizeof(why), tr("The server answered with status %d."), st);
            show_error(fetch_url(), st == 404 ? tr("Page not found") : tr("Cannot open page"), why);
        } else if (e && !len) {
            show_error(fetch_url(), tr("Cannot open page"), net_reason(e));
        } else {
            show_body(fetch_url(), body, len);
            if (e) snprintf(g_msg, sizeof(g_msg), tr("The page is incomplete: %s"), net_reason(e));
        }
        next_image();
        return 1;
    }
    return next_image() || g_job != JOB_NONE;
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static void place_bar(void) {
    static const struct { const char *label; int32_t w; } B[B_COUNT] = {
        { "<", 30 }, { ">", 30 }, { TR_N("Refresh"), 68 }, { TR_N("Home"), 36 },
    };
    int32_t x = 8;
    for (int i = 0; i < B_COUNT; i++) {
        zui_button_init(&g_btn[i], i, x, 6, B[i].w, 28, tr(B[i].label), 0);
        x += B[i].w + 6;
    }
    g_addr.x = x;
    g_addr.y = 6;
    g_addr.h = 28;
    g_addr.w = g_win.surf.w - x - 8;
}

static void enable(int id, int on) {
    if (on) g_btn[id].state &= ~ZUI_STATE_DISABLED;
    else    g_btn[id].state = ZUI_STATE_DISABLED;
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    char line[URL_MAX + 32], to[URL_MAX];
    if (g_laid_w != view_w()) relayout();

    layout_paint(&g_lay, s, BAR_H, view_h(), g_scroll, g_hover);
    zui_fill_rect(s, view_w(), BAR_H, SCROLL_W, view_h(), t->bg);
    zui_draw_scrollbar(s, view_w() + 2, BAR_H + 2, view_h() - 4, g_lay.height, view_h(), g_scroll);

    zui_fill_rect(s, 0, 0, s->w, BAR_H, t->panel);
    enable(B_BACK, g_hist_i > 0);
    enable(B_FWD, g_hist_i + 1 < g_hist_n);
    g_btn[B_LOAD].label = g_job == JOB_NONE ? tr("Refresh") : tr("Stop");
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    zui_textbox_draw(s, &g_addr);

    int32_t fy = s->h - STATUS_H;
    zui_fill_rect(s, 0, fy, s->w, STATUS_H, t->panel);
    zui_fill_rect(s, 0, fy, s->w, 1, t->border);
    if (g_hover && url_resolve(g_url, g_hover->attr, to) == 0) snprintf(line, sizeof(line), "%s", to);
    else if (g_job == JOB_PAGE)  snprintf(line, sizeof(line), tr("Loading... %d KB"), fetch_received() / 1024);
    else if (g_job == JOB_IMAGE) snprintf(line, sizeof(line), tr("Loading images..."));
    else snprintf(line, sizeof(line), "%s", g_msg[0] ? g_msg : tr("Ready"));
    zui_draw_text_clipped(s, 10, fy + 4, s->w - 20, line, t->text_dim, 0, 0);
    zui_win_present(&g_win);
}

/* ── Olaylar ────────────────────────────────────────────────────────────── */

static void addr_focus(int clear) {
    zui_textbox_set(&g_addr, clear ? "" : g_url);
    g_addr.state |= ZUI_STATE_FOCUSED;
}

static void addr_leave(void) {
    g_addr.state &= ~ZUI_STATE_FOCUSED;
    addr_show();
}

static void command(int id) {
    if (id == B_BACK) go_history(-1);
    if (id == B_FWD)  go_history(1);
    if (id == B_HOME) go(HOME_URL, GO_NEW);
    if (id == B_LOAD) { if (g_job != JOB_NONE) stop(); else go(g_url, GO_RELOAD); }
}

static int on_key(const struct zx_event *ev) {
    int32_t page = view_h() - STEP;
    if ((ev->mods & ZX_MOD_CTRL) && (ev->a == 'l')) { addr_focus(1); return 1; }
    if (ev->a == ZX_KEY_F5) { if (g_job == JOB_NONE) command(B_LOAD); return 1; }
    if (g_addr.state & ZUI_STATE_FOCUSED) {
        if (ev->a == ZX_KEY_ESC) { addr_leave(); return 1; }
        int r = zui_textbox_event(&g_addr, ev);
        if (r == 2) {
            char to[URL_MAX];
            g_addr.state &= ~ZUI_STATE_FOCUSED;
            if (url_from_input(g_addr.text, to) == 0) go(to, GO_NEW);
            else addr_show();
        }
        return r != 0;
    }
    if ((ev->mods & ZX_MOD_ALT) && ev->a == ZX_KEY_LEFT)  { go_history(-1); return 1; }
    if ((ev->mods & ZX_MOD_ALT) && ev->a == ZX_KEY_RIGHT) { go_history(1); return 1; }
    switch (ev->a) {
        case ZX_KEY_ESC:  stop(); return 1;
        case ZX_KEY_UP:   scroll_to(g_scroll - STEP); return 1;
        case ZX_KEY_DOWN: scroll_to(g_scroll + STEP); return 1;
        case ZX_KEY_PGUP: scroll_to(g_scroll - page); return 1;
        case ZX_KEY_PGDN: scroll_to(g_scroll + page); return 1;
        case ZX_KEY_HOME: scroll_to(0); return 1;
        case ZX_KEY_END:  scroll_to(g_lay.height); return 1;
        default: break;
    }
    if (ev->b == ' ') { scroll_to(g_scroll + page); return 1; }
    return 0;
}

static void drag_bar(int32_t y) {
    /* height x fare: 40000 öğe x 20000 piksellik sayfada taşmasın diye önce bölünür */
    scroll_to(g_lay.height / view_h() * (y - BAR_H) + g_lay.height % view_h() * (y - BAR_H) / view_h() - view_h() / 2);
}

static int on_event(const struct zx_event *ev) {
    if (ev->type == ZX_EV_RESIZE) {
        if (zui_win_remap(&g_win) == 0) place_bar();
        return 1;
    }
    if (ev->type == ZX_EV_KEY_DOWN) return on_key(ev);
    if (ev->type == ZX_EV_MOUSE_WHEEL) { scroll_to(g_scroll - (ev->a > 0 ? STEP : -STEP)); return 1; }
    if (ev->type != ZX_EV_MOUSE_MOVE && ev->type != ZX_EV_MOUSE_DOWN && ev->type != ZX_EV_MOUSE_UP) return 0;

    int dirty = 0, in_view = ev->y >= BAR_H && ev->y < BAR_H + view_h();
    if (ev->type == ZX_EV_MOUSE_UP) g_bar_drag = 0;
    if (g_bar_drag) { drag_bar(ev->y); return 1; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && in_view && ev->x >= view_w()) {
        g_bar_drag = 1;
        drag_bar(ev->y);
        return 1;
    }

    int was = g_addr.state & ZUI_STATE_FOCUSED;
    dirty |= zui_textbox_event(&g_addr, ev);
    if (was && !(g_addr.state & ZUI_STATE_FOCUSED)) addr_show();

    const dom_node_t *over = in_view && ev->x < view_w() ? layout_link_at(&g_lay, ev->x, ev->y - BAR_H + g_scroll) : 0;
    if (over != g_hover) { g_hover = over; dirty = 1; }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && over) { go_link(over); return 1; }

    for (int i = 0; i < B_COUNT; i++) {
        int r = zui_button_event(&g_btn[i], ev);
        g_btn[i].state &= ~ZUI_STATE_FOCUSED;      /* boşluk sayfayı kaydırsın, düğmeye basmasın */
        if (r == 1) command(i);
        dirty |= r;
    }
    return dirty != 0;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

static int same_url(const char *base, const char *href, const char *want) {
    char out[URL_MAX];
    int r = url_resolve(base, href, out);
    return want ? r == 0 && !strcmp(out, want) : r < 0;
}

static dom_doc_t *parse(const char *html) { return html_parse(html, (uint32_t)strlen(html)); }

static int items(int kind) {
    int n = 0;
    for (int i = 0; i < g_lay.count; i++) n += g_lay.item[i].kind == kind;
    return n;
}

static const item_t *item(int kind, int nth) {
    for (int i = 0; i < g_lay.count; i++) if (g_lay.item[i].kind == kind && nth-- == 0) return &g_lay.item[i];
    return 0;
}

static int item_is(int nth, const char *text) {
    const item_t *it = item(IT_TEXT, nth);
    return it && it->len == strlen(text) && !memcmp(it->text, text, (size_t)it->len);
}

/* html'yi w genişliğinde yerleştirir; belge sonraki lay()'e kadar yaşar */
static void lay(const char *html, int32_t w) {
    static dom_doc_t *doc;
    layout_free(&g_lay);
    dom_free(doc);
    doc = html ? parse(html) : 0;
    if (doc) layout_build(&g_lay, doc, w);
}

static void test_url(void) {
    char out[URL_MAX];
    app_check(url_from_input(" example.com/a ", out) == 0 && !strcmp(out, "http://example.com/a") &&
              url_from_input("/disk/fat0/a.htm", out) == 0 && url_is_local(out) &&
              url_from_input("file:///disk/fat0/a.htm", out) == 0 && url_is_local(out) && url_from_input("  ", out) < 0,
              "aurora: adres cubugu metni");
    const char *b = "http://h:8080/a/b.htm?x=/1/";
    app_check(same_url(b, "c.htm", "http://h:8080/a/c.htm") && same_url(b, "/c", "http://h:8080/c") &&
              same_url(b, "../d/./e", "http://h:8080/d/e") && same_url(b, "../../../e", "http://h:8080/e") &&
              same_url(b, "?y=2", "http://h:8080/a/b.htm?y=2") && same_url(b, "//k/z", "http://k/z") &&
              same_url("http://h", "c", "http://h/c") && same_url(b, "c d#son", "http://h:8080/a/c%20d") &&
              same_url(b, "https://k/", "https://k/"), "aurora: goreli baglantilar");
    app_check(same_url(DISK "/WEB/a.htm", "b.htm", DISK "/WEB/b.htm") && same_url(DISK "/WEB/a.htm", "/b.htm", DISK "/b.htm") &&
              same_url(HOME_URL, "/index.html", DISK "/index.html"), "aurora: diskteki sayfanin baglantilari");
    app_check(same_url(b, "file:///disk/fat0/cfg/login.cfg", 0) && same_url(b, "javascript:alert(1)", 0) &&
              same_url(b, "mailto:a@b", 0) && same_url(b, "#son", 0) && same_url(b, "", 0) &&
              same_url(b, "/disk/fat0/cfg/login.cfg", "http://h:8080/disk/fat0/cfg/login.cfg"),
              "aurora: ag sayfasi yerel dosyaya baglanamaz");
}

static void test_html(void) {
    static const char *const odd[] = {
        "", "<", "<>", "</", "</p>", "<p", "<p><b><i>kapanmamis", "</div></div></div>", "<a href=\"tirnak kapanmadi>x</a>",
        "<img src=", "<!-- bitmeyen yorum", "<!DOCTYPE", "&#99999999999;&#xZZ;&bilinmeyen;&", "<script>while(1){}", "<style>",
        "<p =\"\" =x>", "<ol><li>1<li>2</ol></ol>", "<table><tr><td><table><tr>", "\xC3", "<b \xFF=\xE2\x80>\xF0\x9F", "a < b",
    };
    int ok = 1;
    for (int i = 0; i < (int)(sizeof(odd) / sizeof(odd[0])); i++) {
        lay(odd[i], 300);
        if (g_lay.height <= 0) ok = 0;
    }
    app_check(ok, "aurora: bozuk HTML parcalari ayristirilir ve yerlestirilir");

    const uint32_t N = 100000;
    char *big = malloc(N + 1);
    if (big) {
        static const char *const unit[] = { "<div>", "<table><tr><td>", "<ul><li>", "<blockquote>", "<a x=\"" };
        big[N] = '\0';
        for (int k = 0; k < (int)(sizeof(unit) / sizeof(unit[0])); k++) {
            for (uint32_t i = 0, n = (uint32_t)strlen(unit[k]); i < N; i++) big[i] = unit[k][i % n];
            lay(big, 300);
            if (g_lay.height <= 0) ok = 0;
        }
        app_check(ok, "aurora: 100 KB ic ice etiket cokertmiyor");
        free(big);
    } else app_check(0, "aurora: test bellegi");

    lay("<title>x</title><p>bir &amp; iki&uuml;&#252;<p>uc", 300);
    app_check(items(IT_TEXT) == 2 && item_is(0, "bir & iki\xC3\xBC\xC3\xBC") && item_is(1, "uc"), "aurora: karakter basvurulari, kapanmamis <p>");
    lay("<input><meta>gorunur<script>gizli</script><style>b{}</style>", 300);
    app_check(items(IT_TEXT) == 1 && item_is(0, "gorunur"), "aurora: input/meta metni yutmaz, script gosterilmez");
}

static void test_layout(void) {
    lay("bir iki uc dort bes alti yedi sekiz", 124);              /* satır: 100 piksel = 12 harf */
    app_check(items(IT_TEXT) == 4 && item_is(0, "bir iki uc") && item_is(1, "dort bes") && item(IT_TEXT, 1)->y > item(IT_TEXT, 0)->y,
              "aurora: satir kaydirma");
    lay("abcdefghijklmnopqrstuvwxyz", 124);
    app_check(items(IT_TEXT) == 3 && item_is(0, "abcdefghijkl") && item_is(2, "yz"), "aurora: satirdan uzun kelime bolunur");
    lay("<p>a <b>b</b> <a href=\"/x\">c d</a></p>", 300);
    const item_t *a = item(IT_TEXT, 2);
    app_check(items(IT_TEXT) == 3 && a && a->x == 12 + 4 * 8 && a->link && !strcmp(a->link->attr, "/x") &&
              layout_link_at(&g_lay, a->x + 1, a->y + 1) == a->link && !layout_link_at(&g_lay, 13, a->y + 1),
              "aurora: satir ici bicim ve baglanti alani");
    lay("<table><tr><td>a<br>b<td>c</table>", 300);
    const item_t *c0 = item(IT_CELL, 0), *c1 = item(IT_CELL, 1);
    app_check(items(IT_CELL) == 2 && c0->y == c1->y && c0->h == c1->h && c1->x > c0->x && item(IT_TEXT, 2)->y == item(IT_TEXT, 0)->y,
              "aurora: tablo hucreleri yan yana ve esit boyda");
    lay("<ol><li>x<li>y</ol><ul><li>z</ul><pre>a  b\nc</pre>", 300);
    app_check(items(IT_NUMBER) == 2 && item(IT_NUMBER, 1)->len == 2 && items(IT_DOT) == 1 && item_is(3, "a  b") && item_is(4, "c"),
              "aurora: listeler ve <pre>");

    zui_surface_t *s = zui_image_create(200, 100);
    lay("<div bgcolor=\"#ff0000\"><br><br></div>", 200);
    if (s) layout_paint(&g_lay, s, 20, 60, 0, 0);
    app_check(s && (s->pixels[(20 + 20) * s->pitch + 100] & 0xFFFFFF) == 0xFF0000 && (s->pixels[(20 + 20) * s->pitch + 2] & 0xFFFFFF) == 0xFAFAFA &&
              (s->pixels[10 * s->pitch + 100] & 0xFFFFFF) == 0, "aurora: zemin rengi cizilir, gorunumun disina tasmaz");
    zui_image_destroy(s);
}

static int wait_job(void) {
    for (int i = 0; i < 1500; i++) {
        if (!work() && g_job == JOB_NONE) return 0;
        sleep(10);
    }
    stop();
    return -1;
}

static int wait_save(void) {
    for (int i = 0; i < 1500; i++) {
        if (save_poll()) return 0;
        sleep(10);
    }
    return -1;
}

static void test_download(void) {
    char here[URL_MAX];
    struct stat st = { 0 }, want = { 0 };
    int code = -1, up = 0;
    const char *av[] = { "httpd", "8086", "--max", "3", 0 };
    int pid = spawnvp("httpd", av);
    for (int i = 0; i < 100 && !up; i++) {
        int s = net_dial(htonl(0x7F000001), 8086);
        if (s >= 0) { close(s); up = 1; } else sleep(50);
    }
    strcpy(here, g_url);
    go("http://127.0.0.1:8086/autest.png?x=1", GO_NEW);
    int started = g_save_pid > 0 && g_job == JOB_NONE && !strcmp(g_url, here);
    int done = started && wait_save() == 0;
    stat(DISK "/autest.png", &want);
    app_check(up && done && stat(g_save_path, &st) == 0 && st.st_size > 0 && st.st_size == want.st_size && strstr(g_save_path, "/downloads/autest"),
              "aurora: dosya baglantisi downloads klasorune iner, sayfa degismez");
    if (done) unlink(g_save_path);
    go("http://127.0.0.1:8086/yok.zip", GO_NEW);
    app_check(wait_save() == 0 && stat(g_save_path, &st) < 0, "aurora: inmeyen dosya bildirilir, yarim dosya kalmaz");
    if (pid > 0) wait_pid(pid, &code);
    app_check(code == 0 && is_download("http://a/b.PDF?q") && !is_download("http://a/b.html") && !is_download("http://a.zip/"), "aurora: indirilecek adresler secilir");
}

static void test_pages(void) {
    lay(0, 0);
    g_win.surf.w = 640;                            /* pencere yok; yerleşim bu boya göre */
    g_win.surf.h = 480;
    go(HOME_URL, GO_NEW);
    go(DISK "/index.html", GO_NEW);
    app_check(g_doc && !strcmp(g_doc->title, "Aurora Ozellik Testi") && g_lay.height > view_h() && item(IT_TEXT, 0),
              "aurora: diskteki sayfa acildi");
    scroll_to(100);
    go(DISK "/yok.htm", GO_NEW);
    app_check(g_hist_n == 3 && !strcmp(g_doc->title, tr("Cannot open file")), "aurora: olmayan dosya hata sayfasi gosterir");
    go_history(-1);
    int back = g_hist_i == 1 && g_scroll == 100 && !strcmp(g_url, DISK "/index.html");
    go_history(-1);
    go(DISK "/notes.txt", GO_NEW);
    app_check(back && g_hist_n == 2 && g_hist_i == 1 && g_lay.count > 0, "aurora: geri gidince konum korunur, yeni sayfa ileriyi siler");

    /* autest.htm: systest hazırlar (üç resimli sayfa); Aurora diskin köküne yazamaz */
    go(DISK "/autest.htm", GO_NEW);
    next_image();
    const item_t *i0 = item(IT_IMAGE, 0), *i2 = item(IT_IMAGE, 2);
    app_check(i0 && i0->node->img && i0->w == 28 && i0->h == 28 && item(IT_IMAGE, 1)->node->img && i2 && !i2->node->img,
              "aurora: sayfadaki resimler yuklenir, eksik resim yer tutar");

    const char *av[] = { "httpd", "8084", "--max", "5", 0 };
    int st = -1, up = 0, pid = spawnvp("httpd", av);
    for (int i = 0; i < 100 && !up; i++) {
        int s = net_dial(htonl(0x7F000001), 8084);
        if (s >= 0) { close(s); up = 1; } else sleep(50);
    }
    app_check(pid > 0 && up, "aurora: deneme sunucusu acildi");
    go("http://127.0.0.1:8084/autest.htm", GO_NEW);               /* sayfa + 3 resim: 4 istek */
    app_check(g_job == JOB_PAGE && wait_job() == 0 && !strcmp(g_url, "http://127.0.0.1:8084/autest.htm"), "aurora: sayfa agdan indirildi");
    int got = 0;
    for (int i = 0; g_doc && i < g_doc->count; i++) got += g_doc->node[i].img != 0;
    app_check(got == 2 && g_imgs == 3, "aurora: agdaki sayfanin resimleri indirildi");
    if (pid > 0) wait_pid(pid, &st);
    app_check(st == 0, "aurora: sunucu 5 baglantida kapandi");

    test_download();

    go("http://127.0.0.1:8084/", GO_NEW);
    app_check(wait_job() == 0 && fetch_error() == ECONNREFUSED && !strcmp(g_doc->title, tr("Cannot open page")), "aurora: kapali sunucu hata sayfasi gosterir");
    go("https://127.0.0.1/", GO_NEW);
    app_check(wait_job() == 0 && fetch_error() == EPROTONOSUPPORT, "aurora: https bildirilir");

    /* Yanıt vermeyen sunucu: durdurmak beklememeli, alt işlem kalmamalı */
    struct sockaddr_in sa;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    net_addr(&sa, htonl(0x7F000001), 8085);
    if (srv >= 0 && bind(srv, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(srv, 2) == 0) {
        go("http://127.0.0.1:8085/", GO_NEW);
        sleep(300);
        int busy = !fetch_pump() && g_job == JOB_PAGE, t0 = uptime_ms();
        stop();
        app_check(busy && uptime_ms() - t0 < 1500 && g_job == JOB_NONE && wait_nohang(-1, &st) < 0, "aurora: suren indirme hemen durur");
    } else app_check(0, "aurora: 8085 dinlenemedi");
    if (srv >= 0) close(srv);
}

static int self_test(void) {
    test_url();
    test_html();
    test_layout();
    test_pages();
    return g_apptest_fail != 0;
}

/* ── Program ────────────────────────────────────────────────────────────── */

int main(int argc, char **argv) {
    char url[URL_MAX];
    if (fetch_is_helper(argc, argv)) return fetch_helper(argv);
    zui_textbox_init(&g_addr, 0, 0, 0, 0, tr("Type an address: example.com or /disk/fat0/index.html"));
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zui_win_open(&g_win, APP_NAME, ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 760, 520, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("aurora: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(g_win.id, 380, 240);
    place_bar();
    go(argc > 1 && url_from_input(argv[1], url) == 0 ? url : HOME_URL, GO_NEW);
    work();                                        /* diskteki sayfanın resimleri */
    draw();

    for (int quit = 0; !quit; ) {
        struct zx_event ev;
        int r = zui_win_poll(&g_win, &ev, g_job != JOB_NONE ? 20 : g_save_pid > 0 ? 250 : -1), dirty = 0;
        if (r < 0) break;
        for (; r == 1 && !quit; r = zui_win_poll(&g_win, &ev, 0)) {      /* biriken olaylar tek çizimde */
            if (ev.type == ZX_EV_CLOSE) quit = 1;
            else dirty |= on_event(&ev);
        }
        if (quit) break;
        dirty |= work();
        dirty |= save_poll();
        if (dirty) draw();
    }
    stop();
    zui_win_close(&g_win);
    return 0;
}
