/* =============================================================================
 * ZeruX OS — Dosya Gezgini: bilgisayara bağlı SATA diskler
 * File: user_apps/apps/explorer/disks.c
 * =============================================================================
 */
#include "disks.h"
#include "lang.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "sysinfo.h"

static ex_disk_t g_disk[DISKS_MAX];
static int       g_disks;

int disks_parse(char *text) {
    ex_disk_t *d = 0;
    g_disks = 0;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (!next) break;                        /* yarım satır */
        *next++ = '\0';
        char *kind = sys_field(&line);
        if (!strcmp(kind, "disk")) {             /* disk  ad  MB  model  [system] */
            char *name = sys_field(&line), *mb = sys_field(&line), *model = sys_field(&line);
            d = 0;
            if (g_disks == DISKS_MAX || !strcmp(sys_field(&line), "system")) continue;
            d = &g_disk[g_disks++];
            memset(d, 0, sizeof(*d));
            strncpy(d->name, name, sizeof(d->name) - 1);
            strncpy(d->model, model, sizeof(d->model) - 1);
            d->mb = (unsigned)atoi(mb);
        } else if (d && !strcmp(kind, "part") && d->parts < PARTS_MAX) {      /* part  MB  tür */
            d->part[d->parts].mb = (unsigned)atoi(sys_field(&line));
            strncpy(d->part[d->parts++].fs, sys_field(&line), sizeof(d->part[0].fs) - 1);
        }
    }
    return g_disks;
}

int disks_load(void) {
    static char text[2048];
    return sys_read_text("/live/disks", text, sizeof(text)) < 0 ? 0 : disks_parse(text);
}

const ex_disk_t *disks_at(int i) { return i >= 0 && i < g_disks ? &g_disk[i] : 0; }

static void size_text(unsigned mb, char *out, int cap) {
    if (mb < 1024) snprintf(out, cap, "%u MB", mb);
    else           snprintf(out, cap, "%u GB", (mb + 512) / 1024);
}

void disks_label(int i, char *out, int cap) {
    char size[16];
    size_text(g_disk[i].mb, size, sizeof(size));
    snprintf(out, cap, tr("Disk %s"), size);
}

void disks_draw(zui_surface_t *s, int i, int32_t x, int32_t y, int32_t w, int32_t h) {
    const zui_theme_t *t = zui_theme_get();
    const ex_disk_t *d = disks_at(i);
    char line[96], size[16];
    if (!d) return;
    size_text(d->mb, size, sizeof(size));
    snprintf(line, sizeof(line), "%s  %s", d->model[0] ? d->model : d->name, size);
    zui_draw_text_clipped(s, x + 14, y + 12, w - 28, line, t->accent_hi, 0, t->bg);
    zui_draw_text_clipped(s, x + 14, y + 32, w - 28, tr("ZeruX does not open or write to this disk yet."), t->text_dim, 0, t->bg);
    if (!d->parts) zui_draw_text_clipped(s, x + 14, y + 62, w - 28, tr("No partitions found."), t->text_dim, 0, t->bg);
    for (int k = 0; k < d->parts; k++) {
        int32_t ry = y + 58 + k * 26;
        const char *fs = d->part[k].fs;
        if (ry + 26 > y + h) break;
        if (!(k & 1)) zui_fill_rect(s, x, ry, w, 26, t->bg_deep);
        zui_fill_round_rect(s, x + 14, ry + 8, 14, 10, 2, t->accent);
        snprintf(line, sizeof(line), tr("Partition %d"), k + 1);
        zui_draw_text_over(s, x + 38, ry + 5, line, t->text);
        size_text(d->part[k].mb, size, sizeof(size));
        zui_draw_text_over(s, x + 160, ry + 5, size, t->text);
        const char *what = !strcmp(fs, "NTFS") || !strcmp(fs, "exFAT") ? "Windows" : !strcmp(fs, "ext2/3/4") ? "Linux" : !strcmp(fs, "swap") ? tr("Linux swap") : "";
        snprintf(line, sizeof(line), "%s%s%s%s", !strcmp(fs, "-") ? tr("Unknown") : fs, *what ? "  (" : "", what, *what ? ")" : "");
        zui_draw_text_clipped(s, x + 250, ry + 5, w - 264, line, t->text_dim, 0, t->bg);
    }
}
