/* =============================================================================
 * ZeruX OS — Masaüstü: açık pencereler
 * File: user_apps/apps/desktop/wins.c
 * =============================================================================
 */
#include "shell.h"
#include "stdlib.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

static win_t g_win[ZX_WIN_MAX];
static int   g_count;
static struct zx_win_info g_info[ZX_WIN_MAX];

/* Pencerenin sahibi hangi program? /live/tasks: "[PCB] PID: 9  Name: aurora.elf  State: ..." */
static int app_of_pid(int pid) {
    static char text[ZX_TASKS_TEXT];
    char want[24];
    int fd = open("/live/tasks", O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < (int)sizeof(text) - 1 && (r = read(fd, text + n, sizeof(text) - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    snprintf(want, sizeof(want), "PID: %d ", pid);
    char *p = strstr(text, want), *name = p ? strstr(p, "Name: ") : 0, *end = name ? strchr(name + 6, ' ') : 0;
    if (!end) return -1;
    *end = '\0';
    return dock_app_of(name + 6);
}

static int listed(const struct zx_win_info *w, int self) {
    return w->layer == ZX_WIN_LAYER_NORMAL && !(w->flags & ZX_WIN_FLAG_NO_CHROME) && w->owner_pid != self &&
           (w->visible || w->state == ZX_WIN_STATE_MINIMIZED);
}

int wins_refresh(void) {
    int n = zwin_list(g_info, ZX_WIN_MAX), self = getpid(), changed = 0, kept = 0;
    if (n < 0) return 0;
    for (int i = 0; i < g_count; i++) {                   /* kapananları çıkar, kalanları güncelle */
        win_t w = g_win[i];
        int k = 0;
        while (k < n && !(g_info[k].id == w.id && g_info[k].owner_pid == w.pid && listed(&g_info[k], self))) k++;
        if (k == n) { changed = 1; continue; }
        if (w.state != g_info[k].state || w.focused != g_info[k].focused || strcmp(w.title, g_info[k].title)) {
            changed = 1;
            w.state = g_info[k].state;
            w.focused = g_info[k].focused;
            strcpy(w.title, g_info[k].title);
        }
        g_win[kept++] = w;
    }
    g_count = kept;
    for (int k = 0; k < n; k++) {
        int i = 0;
        if (!listed(&g_info[k], self)) continue;
        while (i < kept && g_win[i].id != g_info[k].id) i++;
        if (i < kept || g_count >= ZX_WIN_MAX) continue;
        win_t *w = &g_win[g_count++];
        w->id = g_info[k].id;
        w->pid = g_info[k].owner_pid;
        w->state = g_info[k].state;
        w->focused = g_info[k].focused;
        strcpy(w->title, g_info[k].title);
        w->app = app_of_pid(w->pid);
        changed = 1;
    }
    return changed;
}

int          wins_count(void) { return g_count; }
const win_t *wins_at(int i)   { return &g_win[i]; }

void wins_click(int i) {
    if (g_win[i].focused) zwin_minimize(g_win[i].id, 1);
    else                  zwin_focus(g_win[i].id);
}

int wins_over(int32_t x, int32_t y, int32_t w, int32_t h) {
    for (int i = 0, n = zwin_list(g_info, ZX_WIN_MAX); i < n; i++) {
        const struct zx_win_info *k = &g_info[i];
        if (k->layer == ZX_WIN_LAYER_NORMAL && k->visible && k->x < x + w && k->x + k->w > x && k->y < y + h && k->y + k->h > y) return 1;
    }
    return 0;
}

int wins_covering(int32_t x, int32_t y) {
    int n = zwin_list(g_info, ZX_WIN_MAX);
    for (int i = 0; i < n; i++)
        if (g_info[i].layer == ZX_WIN_LAYER_NORMAL && g_info[i].visible &&
            zui_pt_in(x, y, g_info[i].x, g_info[i].y, g_info[i].w, g_info[i].h)) return 1;
    return 0;
}
