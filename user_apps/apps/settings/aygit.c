/* =============================================================================
 * ZeruX OS — Ayarlar: Aygıtlar
 * File: user_apps/apps/settings/aygit.c
 * =============================================================================
 * Diskler (/live/disks), USB aygıtları (/live/usb), ses ve ağ kartı. Açılmış USB belleklerin
 * yanında "Çıkar" düğmesi durur.
 */
#include "settings.h"
#include "lang.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "sysinfo.h"

#define ROWS_MAX 40
#define SHOWN    12
#define TOP      52
#define NAME_X   (PAGE_X + 140)
#define STATE_W  126
#define STATE_X  (PAGE_X + PAGE_W - STATE_W)

typedef struct { char kind[40], name[64], state[40]; int drive, bad; } item_t;       /* drive: çıkarılabilir bellek, yoksa -1 */

static item_t      g_item[ROWS_MAX];
static int         g_items, g_top;
static const char *g_note = "";

static item_t *add(const char *kind, const char *name, const char *state) {
    static item_t spare;
    item_t *i = g_items < ROWS_MAX ? &g_item[g_items++] : &spare;
    memset(i, 0, sizeof(*i));
    strncpy(i->kind, kind, sizeof(i->kind) - 1);
    strncpy(i->name, name, sizeof(i->name) - 1);
    strncpy(i->state, state, sizeof(i->state) - 1);
    i->drive = -1;
    return i;
}

static char *next_line(char **p) {
    char *line = *p, *end = strchr(line, '\n');
    if (!end) return 0;                          /* yarım satır */
    *end = '\0';
    *p = end + 1;
    return line;
}

static void add_disks(char *text) {
    for (char *line; (line = next_line(&text)); ) {
        char size[80];
        if (strcmp(sys_field(&line), "disk")) continue;
        char *name = sys_field(&line);
        unsigned mb = (unsigned)atoi(sys_field(&line));
        char *model = sys_field(&line);
        if (mb < 1024) snprintf(size, sizeof(size), "%u MB  %s", mb, *model ? model : name);
        else           snprintf(size, sizeof(size), "%u GB  %s", (mb + 512) / 1024, *model ? model : name);
        add(tr("Disk"), size, !strcmp(sys_field(&line), "system") ? tr("system disk") : tr("connected"));
    }
}

static void add_usb(char *text) {
    for (char *line; (line = next_line(&text)); ) {
        char *kind = sys_field(&line), *drv = sys_field(&line), *speed = sys_field(&line), *id = sys_field(&line);
        sys_field(&line);                        /* takılı olduğu yer */
        char *name = sys_field(&line);
        int none = !strcmp(drv, "-");
        add(usb_kind_text(kind), *name ? name : id, none ? tr("no driver") : speed)->bad = none;
    }
}

static void init(void) { g_top = 0; g_note = ""; }

static void refresh(void) {
    static char text[2048];
    int n[USB_DRIVES], drives = usb_drives(n);
    sound_info_t snd;
    net_info_t net;
    g_items = 0;
    if (sys_read_text("/live/disks", text, sizeof(text)) >= 0) add_disks(text);
    for (int i = 0; i < drives; i++) {
        char kind[40], path[16];
        snprintf(kind, sizeof(kind), tr("USB drive %d"), n[i] + 1);
        snprintf(path, sizeof(path), "/disk/usb%d", n[i]);
        add(kind, path, "")->drive = n[i];
    }
    if (sys_read_text("/live/usb", text, sizeof(text)) >= 0) add_usb(text);
    sound_info(&snd);
    add(tr("Sound card"), snd.name[0] ? snd.name : "-", snd.ready ? tr("ready") : tr("not working"))->bad = !snd.ready;
    net_info(&net);
    add(tr("Network card"), net.nic[0] ? net.nic : "-", net.up ? tr("connected") : tr("not connected"))->bad = !net.up;
}

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    if (g_top > g_items - SHOWN) g_top = g_items - SHOWN;
    if (g_top < 0) g_top = 0;
    for (int i = 0; i < SHOWN && g_top + i < g_items; i++) {
        const item_t *k = &g_item[g_top + i];
        int32_t y = TOP + i * ROW_H;
        if (i & 1) zui_fill_rect(s, PAGE_X - 4, y, PAGE_W + 4, ROW_H, t->bg_deep);
        zui_draw_text_clipped(s, PAGE_X, y + 4, NAME_X - PAGE_X - 8, k->kind, t->text, 0, 0);
        zui_draw_text_clipped(s, NAME_X, y + 4, STATE_X - NAME_X - 8, k->name, t->text_dim, 0, 0);
        if (k->drive >= 0) {
            zui_fill_round_rect(s, STATE_X, y + 1, STATE_W - 14, ROW_H - 2, 4, t->raised);
            zui_draw_eject(s, STATE_X + 8, y + 6, t->accent_hi);
            zui_draw_text_clipped(s, STATE_X + 28, y + 4, STATE_W - 44, tr("Eject"), t->white, 0, 0);
        } else zui_draw_text_clipped(s, STATE_X, y + 4, STATE_W - 14, k->state, k->bad ? t->warn : t->text_dim, 0, 0);
    }
    if (g_items > SHOWN) zui_draw_scrollbar(s, PAGE_X + PAGE_W - 10, TOP, SHOWN * ROW_H, g_items, SHOWN, g_top);
    note(s, g_note, t->warn);
}

static void ejected(int status) {
    g_note = !status ? tr("You can remove the USB drive.") : status == EJECT_BUSY ? tr("The drive is in use: close its open files.") : tr("The USB drive could not be ejected.");
    refresh();
}

static int event(const struct zx_event *ev) {
    if (ev->type == ZX_EV_MOUSE_WHEEL) { g_top += ev->a > 0 ? -1 : 1; return 1; }
    if (ev->type != ZX_EV_MOUSE_DOWN || ev->a != ZX_BTN_LEFT || ev->x < STATE_X || ev->y < TOP) return 0;
    int i = g_top + (ev->y - TOP) / ROW_H;
    if ((ev->y - TOP) / ROW_H >= SHOWN || i >= g_items || g_item[i].drive < 0) return 0;
    char name[8];
    snprintf(name, sizeof(name), "usb%d", g_item[i].drive);
    if (run_child("eject.elf", name, ejected) >= 0) g_note = tr("Please wait...");
    return 1;
}

int devices_test(void) {
    char disks[] = "disk\tata0\t476940\tCT500BX500SSD1\t\npart\t512\tFAT32\ndisk\tusb0\t900\t\tsystem\ndisk\tyarim";
    char usb[] = "mouse\thid\t1.5 Mb/s\t46d:c077\tuhci0 port 1\tOptical Mouse\nprinter\t-\t480 Mb/s\t03f0:1234\tehci0 hub 2\t\n";
    g_items = 0;
    add_disks(disks);
    add_usb(usb);
    int ok = g_items == 4 && !strcmp(g_item[0].name, "466 GB  CT500BX500SSD1") && !strcmp(g_item[1].name, "900 MB  usb0") && !strcmp(g_item[1].state, tr("system disk")) &&
             !strcmp(g_item[2].name, "Optical Mouse") && !g_item[2].bad && !strcmp(g_item[3].name, "03f0:1234") && g_item[3].bad;
    for (int i = 0; i < ROWS_MAX + 5; i++) add("a", "b", "c");
    ok = ok && g_items == ROWS_MAX;
    refresh();
    return ok && g_items >= 3;                   /* en az sistem diski, ses, ağ */
}

const page_t PAGE_DEVICES = { "devices", TR_N("Devices"), init, refresh, draw, event };
