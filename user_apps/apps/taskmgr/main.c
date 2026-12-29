/* =============================================================================
 * ZeruX OS — Görev Yöneticisi (pencere)
 * File: user_apps/apps/taskmgr/main.c
 * =============================================================================
 * taskmgr        pencereyi açar
 * taskmgr test   veri katmanını penceresiz dener (systest çağırır)
 */
#include "tasks.h"
#include "apptest.h"
#include "string.h"
#include "syscall.h"
#include "lang.h"
#include "zui.h"

#define ROW_H   20
#define LIST_Y  88
#define FOOT_H  44
#define HOT     85

enum { B_REFRESH, B_KILL, B_COUNT };

static zui_button_t g_btn[B_COUNT];
static int  g_sel = -1;                 /* seçili PID (satır değil: liste yenilenince kaymasın) */
static int  g_scroll;
static int  g_temp = -1;                /* °C; -1: algılayıcı yok */
static char g_status[96];

static int rows_visible(const zui_surface_t *s) {
    int n = (s->h - LIST_Y - FOOT_H) / ROW_H;
    return n < 1 ? 1 : n;
}

static uint32_t state_color(const char *st, const zui_theme_t *t) {
    if (!strcmp(st, "RUNNING")) return t->accent_hi;
    if (!strcmp(st, "READY"))   return t->ok;
    if (!strcmp(st, "ZOMBIE"))  return t->error;
    return t->text_dim;
}

static void draw(zui_window_t *w) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &w->surf;
    char line[96];
    int count = tasks_count(), vis = rows_visible(s);
    if (g_scroll > count - vis) g_scroll = count - vis;
    if (g_scroll < 0) g_scroll = 0;

    zui_clear(s, t->bg);
    zui_fill_rect(s, 0, 0, s->w, 34, t->panel);
    zui_fill_rect(s, 0, 34, s->w, 1, t->border);
    snprintf(line, sizeof(line), tr("%d tasks"), count);
    zui_draw_text_over(s, 12, 9, line, t->accent_hi);
    if (g_temp >= 0) {
        snprintf(line, sizeof(line), tr("Processor: %d °C"), g_temp);
        zui_draw_text_over(s, s->w - 16 - zui_text_width(line), 9, line, g_temp >= HOT ? t->error : t->text);
    }
    int ask = tasks_confirm_pending(g_sel, uptime_ms());
    if (ask) strcpy(line, tr("If init ends, services will not start again."));
    else tasks_memory(line, sizeof(line));
    zui_draw_text_clipped(s, 12, 42, s->w - 24, line, ask ? t->error : t->text_dim, 0, t->bg);

    zui_fill_rect(s, 8, LIST_Y - 24, s->w - 24, 22, t->raised);
    zui_draw_text_over(s, 16, LIST_Y - 21, "PID", t->text);
    zui_draw_text_over(s, 72, LIST_Y - 21, "Program", t->text);
    zui_draw_text_over(s, s->w - 240, LIST_Y - 21, tr("User"), t->text);
    zui_draw_text_over(s, s->w - 130, LIST_Y - 21, tr("Status"), t->text);
    for (int i = 0; i < vis && g_scroll + i < count; i++) {
        const tm_task_t *k = tasks_at(g_scroll + i);
        int32_t y = LIST_Y + i * ROW_H;
        int sel = k->pid == g_sel;
        if (sel)        zui_fill_rect(s, 8, y, s->w - 24, ROW_H, t->title_top);
        else if (i & 1) zui_fill_rect(s, 8, y, s->w - 24, ROW_H, t->bg_deep);
        snprintf(line, sizeof(line), "%d", k->pid);
        zui_draw_text_over(s, 16, y + 2, line, sel ? t->white : t->text);
        zui_draw_text_clipped(s, 72, y + 2, s->w - 320, k->name, sel ? t->white : t->text, 0, t->bg);
        zui_draw_text_clipped(s, s->w - 240, y + 2, 104, k->user[0] ? k->user : tr("kernel"), k->user[0] ? (sel ? t->white : t->text) : t->text_dim, 0, t->bg);
        zui_draw_text_over(s, s->w - 130, y + 2, k->state, state_color(k->state, t));
    }
    zui_draw_scrollbar(s, s->w - 14, LIST_Y, vis * ROW_H, count, vis, g_scroll);

    int32_t fy = s->h - FOOT_H;
    zui_fill_rect(s, 0, fy, s->w, FOOT_H, t->panel);
    zui_fill_rect(s, 0, fy, s->w, 1, t->border);
    if (g_sel >= 0) g_btn[B_KILL].state &= ~ZUI_STATE_DISABLED;
    else            g_btn[B_KILL].state |= ZUI_STATE_DISABLED;
    g_btn[B_KILL].label = ask ? tr("Are you sure?") : tr("End task");
    for (int i = 0; i < B_COUNT; i++) {
        g_btn[i].y = fy + 8;
        zui_button_draw(s, &g_btn[i]);
    }
    zui_draw_text_clipped(s, 232, fy + 14, s->w - 240, ask ? tr("Press again to confirm.") : g_status, t->text_dim, 0, t->panel);
    zui_win_present(w);
}

static void refresh(void) {
    if (tasks_refresh() < 0) strcpy(g_status, "cannot read /live/tasks");
    g_temp = tasks_temperature();
    if (tasks_index(g_sel) < 0) g_sel = -1;         /* seçili görev bitti */
}

static void kill_selected(void) {
    int i = tasks_index(g_sel);
    if (i < 0) return;
    char err[96], name[32];
    strcpy(name, tasks_at(i)->name);
    if (g_sel == getpid()) snprintf(g_status, sizeof(g_status), tr("This is the window itself; close it with X."));
    else if (!tasks_confirm(g_sel, name, uptime_ms())) strcpy(g_status, tr("Ready."));
    else if (tasks_kill(g_sel, err, sizeof(err)) == 0) snprintf(g_status, sizeof(g_status), tr("%s ended."), name);
    else snprintf(g_status, sizeof(g_status), "%s: %s", name, err);
    refresh();
}

static void move_selection(int step, int vis) {
    int i = tasks_index(g_sel) + step, n = tasks_count();
    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    if (i < 0) return;
    g_sel = tasks_at(i)->pid;
    if (i < g_scroll) g_scroll = i;
    if (i >= g_scroll + vis) g_scroll = i - vis + 1;
}

static int on_event(zui_window_t *w, const struct zx_event *ev) {
    int dirty = 0, vis = rows_visible(&w->surf);
    if (ev->type == ZX_EV_RESIZE) { zui_win_remap(w); return 1; }
    if (ev->type == ZX_EV_MOUSE_WHEEL) { g_scroll += ev->a > 0 ? -2 : 2; return 1; }
    if (ev->type == ZX_EV_KEY_DOWN) {
        if (ev->a == ZX_KEY_UP)     { move_selection(-1, vis); dirty = 1; }
        if (ev->a == ZX_KEY_DOWN)   { move_selection(1, vis); dirty = 1; }
        if (ev->a == ZX_KEY_F5)     { refresh(); dirty = 1; }
        if (ev->a == ZX_KEY_DELETE) { kill_selected(); dirty = 1; }
    }
    if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && ev->y >= LIST_Y &&
        ev->y < LIST_Y + vis * ROW_H && ev->x < w->surf.w - 16) {
        int i = g_scroll + (ev->y - LIST_Y) / ROW_H;
        if (i < tasks_count()) { g_sel = tasks_at(i)->pid; dirty = 1; }
    }
    for (int i = 0; i < B_COUNT; i++) {
        int r = zui_button_event(&g_btn[i], ev);
        if (r) dirty = 1;
        if (r == 1 && i == B_REFRESH) { refresh(); strcpy(g_status, tr("Refreshed.")); }
        if (r == 1 && i == B_KILL) kill_selected();
    }
    return dirty;
}

static int self_test(void) {
    char err[80];
    app_check(tasks_refresh() > 0, "taskmgr: gorev listesi okunuyor");
    int i = tasks_index(getpid()), sorted = 1;
    app_check(i >= 0 && !strcmp(tasks_at(i)->state, "RUNNING"), "taskmgr: kendi gorevi RUNNING gorunuyor");
    int k1 = tasks_index(1);
    app_check(i >= 0 && tasks_at(i)->user[0] && k1 >= 0 && !tasks_at(k1)->user[0], "taskmgr: programin kullanicisi var, kernel gorevinin yok");
    app_check(tasks_parse_temperature("cpu 0: kernel\ntemperature 47 C, limit 105 C\n") == 47 && tasks_parse_temperature("cpu 0: kernel\n") == -1,
              "taskmgr: islemci sicakligi okunuyor");
    for (int k = 1; k < tasks_count(); k++) sorted &= tasks_at(k - 1)->pid < tasks_at(k)->pid;
    app_check(sorted, "taskmgr: liste PID sirali");

    const char *av[] = { "taskmgr", "wait", 0 };
    int pid = spawnvp("taskmgr", av), st = 0;
    tasks_refresh();
    app_check(pid > 0 && tasks_index(pid) >= 0, "taskmgr: yeni islem listede");
    app_check(pid > 0 && tasks_kill(pid, err, sizeof(err)) == 0 && wait_pid(pid, &st) == pid && st != 0,
              "taskmgr: islem sonlandirildi");
    app_check(tasks_kill(1, err, sizeof(err)) < 0 && err[0], "taskmgr: kernel gorevi reddediliyor");
    app_check(tasks_confirm(7, "telnetd.elf", 1000), "taskmgr: siradan program onay istemiyor");
    int first = tasks_confirm(5, "init.elf", 1000), held = tasks_confirm(5, "init.elf", 1100);
    app_check(!first && !held && tasks_confirm_pending(5, 1200) && !tasks_confirm_pending(6, 1200),
              "taskmgr: init icin once uyari, basili tus onay degil");
    app_check(tasks_confirm(5, "init.elf", 2000) && !tasks_confirm_pending(5, 2000), "taskmgr: ikinci istek init'i onayliyor");
    first = tasks_confirm(5, "init.elf", 3000);
    app_check(!first && !tasks_confirm(5, "init.elf", 14000), "taskmgr: eski onay gecersiz");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (argc > 1 && !strcmp(argv[1], "wait")) { sleep(10000); return 0; }     /* testin hedefi */

    strcpy(g_status, tr("Ready."));
    zui_theme_load_cfg(ZUI_THEME_PATH);
    zui_window_t win;
    if (zui_win_open(&win, tr("ZeruX Task Manager"), ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 560, 420, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("taskmgr: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(win.id, 420, 240);
    zui_button_init(&g_btn[B_REFRESH], B_REFRESH, 12, 0, 96, 28, tr("Refresh"), 0);
    zui_button_init(&g_btn[B_KILL], B_KILL, 118, 0, 104, 28, tr("End task"), 1);
    refresh();
    draw(&win);

    int last = uptime_ms();
    for (;;) {
        struct zx_event ev;
        int dirty = 0, r = zui_win_poll(&win, &ev, 250);
        if (r < 0 || (r == 1 && ev.type == ZX_EV_CLOSE)) break;
        if (r == 1) dirty = on_event(&win, &ev);
        if (uptime_ms() - last >= 1000) { last = uptime_ms(); refresh(); dirty = 1; }
        if (dirty) draw(&win);
    }
    zui_win_close(&win);
    return 0;
}
