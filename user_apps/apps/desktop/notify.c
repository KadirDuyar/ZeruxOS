/* =============================================================================
 * ZeruX OS — Masaüstü: bildirimler
 * File: user_apps/apps/desktop/notify.c
 * =============================================================================
 * Kernel'in olay kanalını (events.h) dinler. Her bildirim sol üstte birkaç saniye görünür, sesi
 * çalınır ve üst çubuktaki çanın listesine girer. Listenin başında takılı USB bellekler durur:
 * oradan güvenle çıkarılırlar. Bildirime tıklamak varsa ilgili klasörü, yoksa listeyi açar.
 */
#include "shell.h"
#include "files.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"
#include "sys/stat.h"
#include <fcntl.h>
#include <poll.h>

#define KEEP     32                      /* listede kalan bildirim */
#define TOAST_W  360
#define TOAST_H  58
#define TOAST_MS 5000
#define PANEL_W  380
#define PANEL_H  400
#define HEAD_H   42
#define DRIVE_H  36
#define NOTE_H   46
#define BTN_W    110
#define QUIET_MS 1200                    /* arka arkaya gelen bildirimlerin tek sesi olur */

static note_t       g_note[KEEP];        /* 0 en yeni */
static int          g_notes, g_unread, g_fd = -1;
static zui_window_t g_toast, g_panel;
static int          g_open_ms, g_toast_ms, g_scroll, g_eject_pid, g_eject_n;
static int          g_drive[USB_DRIVES], g_drives;
static char         g_lost[16];          /* habersiz çekilen bellek: ardından gelen "umount" ayrıca bildirilmez */

/* ── Olaydan bildirime ──────────────────────────────────────────────────── */

static char *word(char **p) {
    char *w = *p, *end = strchr(w, ' ');
    if (end) { *end = '\0'; *p = end + 1; } else *p = w + strlen(w);
    return w;
}

static int fill(note_t *n, int level, const char *sound, const char *text) {
    n->level = level;
    n->sound = sound;
    strncpy(n->text, text, sizeof(n->text) - 1);
    return 1;
}

int notify_parse(char *line, note_t *n) {
    char text[128];
    memset(n, 0, sizeof(*n));
    word(&line);                                             /* sıra */
    word(&line);                                             /* ms */
    char *topic = word(&line), *what = word(&line);
    if (!strcmp(topic, "disk")) {
        int usb = !strncmp(line, "/disk/usb", 9), k = usb ? line[9] - '0' + 1 : 0;
        if (!strcmp(what, "unreadable"))
            return fill(n, NOTE_WARN, "error", tr("This USB drive cannot be opened: it is not FAT32."));
        if (!usb) return 0;
        if (!strcmp(what, "lost")) {
            strncpy(g_lost, line, sizeof(g_lost) - 1);
            snprintf(text, sizeof(text), tr("USB drive %d was pulled out without ejecting. Files being written may be damaged."), k);
            return fill(n, NOTE_WARN, "detach", text);
        }
        if (!strcmp(what, "umount")) {
            int lost = !strcmp(line, g_lost);
            g_lost[0] = '\0';
            snprintf(text, sizeof(text), tr("USB drive %d can be removed now."), k);
            return lost ? 0 : fill(n, NOTE_INFO, "notify", text);
        }
        if (strcmp(what, "mount")) return 0;
        strncpy(n->open, line, sizeof(n->open) - 1);
        snprintf(text, sizeof(text), tr("USB drive %d is ready. Click to open."), k);
        return fill(n, NOTE_INFO, "attach", text);
    }
    if (!strcmp(topic, "usb")) {
        if (!strcmp(what, "failed")) return fill(n, NOTE_WARN, "error", tr("A USB device does not respond. Unplug it and try another port."));
        char *type = word(&line);
        const char *kind = usb_kind_text(type);
        int on = !strcmp(what, "attach"), none = !strcmp(what, "no-driver");
        if (!strcmp(type, "storage") && !none) return 0;     /* belleği "disk" olayları bildirir */
        if (!on && !none && strcmp(what, "detach")) return 0;
        snprintf(text, sizeof(text), "%s%s%s: %s", kind, *line ? " " : "", line, on ? tr("connected") : none ? tr("ZeruX has no driver for this device") : tr("removed"));
        return fill(n, none ? NOTE_WARN : NOTE_INFO, on ? "attach" : none ? "error" : "detach", text);
    }
    if (!strcmp(topic, "net") && !strncmp(what, "link-", 5)) {
        int up = !strcmp(what, "link-up");
        return fill(n, up ? NOTE_INFO : NOTE_WARN, up ? "attach" : "detach", up ? tr("Network cable connected") : tr("Network cable disconnected"));
    }
    if (!strcmp(topic, "proc") && !strcmp(what, "crash")) {
        snprintf(text, sizeof(text), tr("%s stopped working and was closed."), word(&line));
        return fill(n, NOTE_WARN, "error", text);
    }
    if (!strcmp(topic, "mem") && !strcmp(what, "low")) {
        word(&line);
        snprintf(text, sizeof(text), tr("Memory is running low: %s MB left. Close some programs."), line);
        return fill(n, NOTE_WARN, "error", text);
    }
    if (!strcmp(topic, "cpu") && !strcmp(what, "hot")) {
        snprintf(text, sizeof(text), tr("The processor is very hot: %s °C. Check the fan."), line);
        return fill(n, NOTE_WARN, "error", text);
    }
    if (!strcmp(topic, "watchdog") && !strcmp(what, "stuck")) {
        snprintf(text, sizeof(text), tr("A part of the system does not respond: %s"), line);
        return fill(n, NOTE_WARN, "error", text);
    }
    if (!strcmp(topic, "app") && !strcmp(what, "service")) {
        const char *name = word(&line);
        snprintf(text, sizeof(text), tr("The %s service could not be started. Details: service list"), name);
        return strcmp(line, "failed") ? 0 : fill(n, NOTE_WARN, "error", text);
    }
    return 0;
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

/* Metni en çok iki satıra böler; sığmayanın sonu ".." olur */
static void draw_two(zui_surface_t *s, int32_t x, int32_t y, int32_t w, const char *text, uint32_t color) {
    char line[128];
    int fit = w / 8, all = zui_utf8_count(text, strlen(text));
    if (all <= fit) { zui_draw_text_over(s, x, y + 9, text, color); return; }
    const char *cut = zui_utf8_skip(text, fit), *p = cut;
    while (p > text && *p != ' ') p--;
    if (p > text) cut = p;
    int n = (int)(cut - text);
    if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
    memcpy(line, text, n);
    line[n] = '\0';
    zui_draw_text_over(s, x, y, line, color);
    zui_draw_text_clipped(s, x, y + 18, w, *cut == ' ' ? cut + 1 : cut, color, 0, 0);
}

void notify_bell(zui_surface_t *s, int32_t x, int32_t y, int hover) {
    const zui_theme_t *t = zui_theme_get();
    uint32_t c = g_unread ? t->accent_hi : t->text_dim;
    if (hover || g_panel.id >= 0) zui_fill_round_rect(s, x, y, BELL_W, 28, 4, t->raised);
    zui_fill_rect(s, x + 15, y + 5, 2, 3, c);
    zui_fill_round_rect(s, x + 11, y + 7, 10, 12, 5, c);
    zui_fill_rect(s, x + 11, y + 13, 10, 5, c);
    zui_fill_rect(s, x + 9, y + 18, 14, 2, c);
    zui_fill_rect(s, x + 14, y + 21, 4, 2, c);
    if (g_unread) zui_fill_circle(s, x + 22, y + 8, 4, t->error);
}

static uint32_t level_color(int level) { return level == NOTE_WARN ? zui_theme_get()->warn : zui_theme_get()->accent_hi; }

static void toast_draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_toast.surf;
    zui_clear(s, t->panel);
    zui_draw_rect(s, 0, 0, s->w, s->h, t->border);
    zui_fill_rect(s, 0, 0, 4, s->h, level_color(g_note[0].level));
    draw_two(s, 16, 12, s->w - 28, g_note[0].text, t->white);
    zui_win_present(&g_toast);
}

static int32_t notes_y(void) { return HEAD_H + (g_drives ? g_drives * DRIVE_H + 8 : 0); }
static int rows(void)        { return (PANEL_H - notes_y()) / NOTE_H; }

static void panel_draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_panel.surf;
    char line[48];
    if (g_panel.id < 0) return;
    zui_clear(s, t->panel);
    zui_draw_text_over(s, 14, 13, tr("Notifications"), t->accent_hi);
    if (g_notes) zui_draw_text_over(s, s->w - 14 - zui_text_width(tr("Clear")), 13, tr("Clear"), t->text_dim);
    zui_fill_rect(s, 12, HEAD_H - 4, s->w - 24, 1, t->border);
    for (int i = 0; i < g_drives; i++) {
        int32_t y = HEAD_H + i * DRIVE_H, bx = s->w - 12 - BTN_W;
        zui_fill_round_rect(s, 14, y + 10, 18, 12, 2, t->ok);
        snprintf(line, sizeof(line), tr("USB drive %d"), g_drive[i] + 1);
        zui_draw_text_over(s, 42, y + 8, line, t->white);
        zui_fill_round_rect(s, bx, y + 3, BTN_W, 26, 4, t->raised);
        zui_draw_eject(s, bx + 8, y + 10, t->accent_hi);
        zui_draw_text_clipped(s, bx + 28, y + 8, BTN_W - 32, g_eject_pid > 0 && g_eject_n == g_drive[i] ? tr("Wait...") : tr("Eject"), t->white, 0, 0);
    }
    int32_t y = notes_y();
    if (g_scroll > g_notes - rows()) g_scroll = g_notes - rows();
    if (g_scroll < 0) g_scroll = 0;
    if (!g_notes) zui_draw_text_over(s, 14, y + 12, tr("No notifications"), t->text_dim);
    for (int i = 0; i < rows() && g_scroll + i < g_notes; i++, y += NOTE_H) {
        const note_t *n = &g_note[g_scroll + i];
        zui_fill_circle(s, 20, y + 21, 4, level_color(n->level));
        draw_two(s, 34, y + 5, s->w - 34 - 64, n->text, t->text);
        snprintf(line, sizeof(line), "%02u:%02u", n->hour, n->min);
        zui_draw_text_over(s, s->w - 54, y + 14, line, t->text_dim);
        zui_fill_rect(s, 12, y + NOTE_H - 1, s->w - 24, 1, t->border);
    }
    if (g_notes > rows()) zui_draw_scrollbar(s, s->w - 9, notes_y(), rows() * NOTE_H, g_notes, rows(), g_scroll);
    zui_draw_rect(s, 0, 0, s->w, s->h, t->accent);
    zui_win_present(&g_panel);
}

/* ── Pencereler ─────────────────────────────────────────────────────────── */

static void toast_close(void) {
    if (g_toast.id >= 0) zui_win_close(&g_toast);
    g_toast.id = -1;
}

static void panel_close(void) {
    if (g_panel.id >= 0) zui_win_close(&g_panel);
    g_panel.id = -1;
}

void notify_toggle(void) {
    if (g_panel.id >= 0) { panel_close(); return; }
    toast_close();
    g_drives = usb_drives(g_drive);
    g_scroll = g_unread = 0;
    if (zui_win_open(&g_panel, tr("Notifications"), 8, BAR_H + 6, PANEL_W, PANEL_H, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_RESIZE, ZX_WIN_LAYER_NORMAL) < 0) {
        g_panel.id = -1;
        return;
    }
    zwin_focus(g_panel.id);
    panel_draw();
}

/* Dönüş 1: sesi de çalınmalı. Pencere açmaz: denetimde de kullanılır */
static int keep(const note_t *n) {
    static int last = -QUIET_MS;
    uint16_t t[7] = { 0 };
    int now = uptime_ms(), loud = n->sound && now - last >= QUIET_MS;
    memmove(&g_note[1], &g_note[0], sizeof(g_note) - sizeof(g_note[0]));
    g_note[0] = *n;
    syscall2(ZX_SYS_TIME, 1, (intptr_t)t);
    g_note[0].hour = t[3];
    g_note[0].min = t[4];
    if (g_notes < KEEP) g_notes++;
    if (g_panel.id < 0 && g_unread < KEEP) g_unread++;
    if (loud) last = now;
    return loud;
}

void notify_add(const note_t *n) {
    if (keep(n)) shell_sound(n->sound);
    if (g_panel.id >= 0) { panel_draw(); return; }
    if (g_toast.id < 0 && zui_win_open(&g_toast, "Notification", 8, BAR_H + 6, TOAST_W, TOAST_H, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_RESIZE | ZX_WIN_FLAG_NO_FOCUS,
                                       ZX_WIN_LAYER_TASKBAR) < 0) { g_toast.id = -1; return; }
    g_toast_ms = uptime_ms();
    toast_draw();
}

void notify_text(int level, const char *sound, const char *text) {
    note_t n = { 0 };
    fill(&n, level, sound, text);
    notify_add(&n);
}

static void open_note(const note_t *n) {
    struct stat st;
    if (n->open[0] && stat(n->open, &st) == 0) files_open(n->open);
}

static void eject(int n) {
    char name[8];
    const char *av[] = { BIN_DIR "eject.elf", name, 0 };
    if (g_eject_pid > 0) return;
    snprintf(name, sizeof(name), "usb%d", n);
    g_eject_n = n;
    g_eject_pid = spawn(av[0], av);
    if (g_eject_pid < 0) shell_error(tr("Eject safely"));
}

/* Başarıyı kernel'in "umount" olayı bildirir */
void notify_reaped(int pid, int status) {
    if (pid != g_eject_pid) return;
    g_eject_pid = 0;
    if (status == EJECT_BUSY) notify_text(NOTE_WARN, "error", tr("The drive is in use: close its open files."));
    else if (status) notify_text(NOTE_WARN, "error", tr("The USB drive could not be ejected."));
    panel_draw();
}

static void panel_click(int32_t x, int32_t y) {
    if (y < HEAD_H) {
        if (x >= g_panel.surf.w - 24 - zui_text_width(tr("Clear"))) g_notes = 0;
    } else if (y < notes_y()) {
        int i = (y - HEAD_H) / DRIVE_H;
        if (i >= g_drives) return;
        if (x >= g_panel.surf.w - 12 - BTN_W) { eject(g_drive[i]); return; }
        char path[16];
        snprintf(path, sizeof(path), "/disk/usb%d", g_drive[i]);
        files_open(path);
        panel_close();
    } else {
        int i = g_scroll + (y - notes_y()) / NOTE_H;
        if (i >= g_notes || !g_note[i].open[0]) return;
        open_note(&g_note[i]);
        panel_close();
    }
}

static void panel_tick(void) {
    static int last;
    struct zx_event ev;
    struct zx_mouse_state m;
    int dirty = 0;
    while (g_panel.id >= 0 && zui_win_poll(&g_panel, &ev, 0) == 1) {
        if (zui_popup_dismissed(&g_panel, &ev)) { panel_close(); return; }
        if (ev.type == ZX_EV_MOUSE_WHEEL) g_scroll += ev.a > 0 ? -1 : 1;
        else if (ev.type == ZX_EV_MOUSE_DOWN && ev.a == ZX_BTN_LEFT) panel_click(ev.x, ev.y);
        else continue;
        dirty = 1;
    }
    if (g_panel.id < 0) return;
    /* Masaüstüne tıklamak odağı değiştirmez. Üst çubuk hariç: çana ikinci tık orada kapatır */
    if (zwin_get_mouse(&m) == 0 && m.buttons && m.y >= BAR_H && !zui_pt_in(m.x, m.y, 8, BAR_H + 6, PANEL_W, PANEL_H)) { panel_close(); return; }
    if (uptime_ms() - last >= 500) {
        int now[USB_DRIVES], n = usb_drives(now);
        last = uptime_ms();
        if (n != g_drives || memcmp(now, g_drive, n * sizeof(now[0]))) { memcpy(g_drive, now, sizeof(now)); g_drives = n; dirty = 1; }
    }
    if (dirty) panel_draw();
}

/* ── Döngü ──────────────────────────────────────────────────────────────── */

void notify_open(void) {
    g_toast.id = g_panel.id = -1;
    g_open_ms = uptime_ms();
    g_fd = event_open(0);
    if (g_fd >= 0) fcntl(g_fd, F_SETFD, FD_CLOEXEC);
}

int notify_tick(void) {
    static char buf[1024];
    struct pollfd p = { g_fd, POLLIN, 0 };
    struct zx_event ev;
    int was = g_unread * 2 + (g_panel.id >= 0);
    while (g_fd >= 0 && poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {        /* read() yalnızca bütün satır verir */
        int n = read(g_fd, buf, sizeof(buf) - 1);
        if (n <= 0) { close(g_fd); g_fd = -1; break; }
        buf[n] = '\0';
        for (char *line = buf, *next; *line; line = next) {
            note_t note;
            next = strchr(line, '\n');
            if (next) *next++ = '\0'; else next = line + strlen(line);
            /* Açılışta tanınan aygıtlar yeni takılmış değildir */
            if (notify_parse(line, &note) && (note.level == NOTE_WARN || uptime_ms() - g_open_ms > 5000)) notify_add(&note);
        }
    }
    int click = 0;
    while (g_toast.id >= 0 && zui_win_poll(&g_toast, &ev, 0) == 1) click |= ev.type == ZX_EV_MOUSE_DOWN;
    if (click && g_note[0].open[0]) { if (g_unread) g_unread--; toast_close(); open_note(&g_note[0]); }
    else if (click) notify_toggle();
    if (g_toast.id >= 0 && uptime_ms() - g_toast_ms > TOAST_MS) toast_close();
    panel_tick();
    return was != g_unread * 2 + (g_panel.id >= 0);
}

int notify_test(void) {
    static const struct { const char *line, *part; int level; } T[] = {
        { "1 10 disk mount /disk/usb0", "1", NOTE_INFO }, { "2 10 disk mount /disk/fat0", 0, 0 }, { "3 10 disk umount /disk/usb1", "2", NOTE_INFO },
        { "4 10 disk lost /disk/usb0", "1", NOTE_WARN }, { "5 10 disk umount /disk/usb0", 0, 0 }, { "6 10 disk umount /disk/usb0", "1", NOTE_INFO },
        { "7 10 usb attach mouse QEMU USB Mouse", "QEMU USB Mouse", NOTE_INFO }, { "8 10 usb no-driver printer", ":", NOTE_WARN },
        { "9 10 usb detach camera", ":", NOTE_INFO }, { "9 10 usb attach storage DISK", 0, 0 }, { "10 10 proc crash music.elf 42", "music.elf", NOTE_WARN },
        { "11 10 mem low free-mb 12", "12", NOTE_WARN }, { "12 10 cpu hot 97", "97", NOTE_WARN }, { "13 10 net address 10.0.2.15", 0, 0 },
        { "14 10 app service telnetd failed", "telnetd", NOTE_WARN }, { "15 10 app service telnetd started", 0, 0 }, { "0 0 event lost 9", 0, 0 }, { "", 0, 0 }, { "bozuk", 0, 0 },
    };
    int ok = 1;
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        char line[128];
        note_t n;
        strcpy(line, T[i].line);
        int r = notify_parse(line, &n);
        ok &= T[i].part ? r && n.level == T[i].level && strstr(n.text, T[i].part) && n.sound : !r;
    }
    note_t n = { .level = NOTE_INFO, .sound = "notify" };
    g_toast.id = g_panel.id = -1;
    int loud = keep(&n), quiet = !keep(&n);
    for (int i = 0; i < KEEP + 5; i++) { snprintf(n.text, sizeof(n.text), "%d", i); keep(&n); }
    ok &= loud && quiet && g_notes == KEEP && g_unread == KEEP && !strcmp(g_note[0].text, "36") && !strcmp(g_note[KEEP - 1].text, "5");
    g_notes = g_unread = 0;
    return ok;
}
