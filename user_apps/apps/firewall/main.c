/* =============================================================================
 * ZeruX OS — Güvenlik Duvarı (pencere)
 * File: user_apps/apps/firewall/main.c
 * =============================================================================
 * firewall        pencereyi açar (Kurallar, Kural Ekle, Durum sekmeleri)
 * firewall test   veri katmanını penceresiz dener (systest çağırır)
 */
#include "rules.h"
#include "apptest.h"
#include "kctl.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"
#include "zui.h"

#define ROW_H   20
#define TOP_H   42
#define LIST_Y  52
#define FOOT_H  44

enum { TAB_LIST, TAB_ADD, TAB_STATUS, TAB_COUNT };
enum { B_LIST, B_ADDTAB, B_STATUS,                     /* sekmeler */
       B_REFRESH, B_DEL, B_FLUSH,                      /* Kurallar */
       B_ACTION, B_DIR, B_PROTO, B_ADD,                /* Kural Ekle */
       B_POLICY, B_RESET,                              /* Durum */
       B_COUNT };
enum { T_IP, T_PORT, T_MAC, T_NAME, T_COUNT };

static const signed char BTN_TAB[B_COUNT] = { -1, -1, -1, TAB_LIST, TAB_LIST, TAB_LIST, TAB_ADD, TAB_ADD,
                                              TAB_ADD, TAB_ADD, TAB_STATUS, TAB_STATUS };

/* Basıldıkça sıradaki değere geçen düğmeler: görünen ad ve komut sözcüğü */
typedef struct { const char *label, *word; } choice_t;
static const choice_t ACTIONS[] = { { TR_N("Block"), "drop" }, { TR_N("Allow"), "allow" }, { TR_N("Log"), "log" } };
static const choice_t DIRS[]    = { { TR_N("In and out"), "both" }, { TR_N("Incoming"), "in" }, { TR_N("Outgoing"), "out" } };
static const choice_t PROTOS[]  = { { TR_N("Any protocol"), "any" }, { "TCP", "tcp" }, { "UDP", "udp" }, { "ICMP", "icmp" } };
static int g_action, g_dir, g_proto;

static zui_button_t  g_btn[B_COUNT];
static zui_textbox_t g_box[T_COUNT];
static const char *const BOX_LABEL[T_COUNT] = { TR_N("Source IP"), "Port", "MAC", TR_N("Name") };
static fw_status_t g_st;
static int  g_tab, g_sel = -1, g_scroll, g_confirm;
static char g_msg[128];
static int  g_msg_bad;

static void refresh(void) {
    if (rules_refresh() < 0 || rules_status(&g_st) < 0) { strcpy(g_msg, tr("The kernel did not respond.")); g_msg_bad = 1; }
    if (rules_index(g_sel) < 0) g_sel = -1;
}

static int run(const char *args, const char *ok_msg) {
    char out[128];
    g_msg_bad = rules_command(args, out, sizeof(out)) < 0;
    snprintf(g_msg, sizeof(g_msg), "%s", g_msg_bad ? out : ok_msg);
    refresh();
    return !g_msg_bad;
}

static int rows_visible(const zui_surface_t *s) {
    int n = (s->h - LIST_Y - FOOT_H) / ROW_H;
    return n < 1 ? 1 : n;
}

static void layout(const zui_surface_t *s) {
    int32_t fy = s->h - FOOT_H + 8;
    g_btn[B_REFRESH].y = g_btn[B_DEL].y = g_btn[B_FLUSH].y = fy;
    for (int i = 0; i < T_COUNT; i++) g_box[i].w = s->w - 140;
}

static void draw_list(zui_surface_t *s, const zui_theme_t *t) {
    int count = rules_count(), vis = rows_visible(s);
    if (g_scroll > count - vis) g_scroll = count - vis;
    if (g_scroll < 0) g_scroll = 0;
    if (count == 0) {
        zui_draw_text_over(s, 20, LIST_Y + 12, tr("No rules."), t->text_dim);
        zui_draw_text_over(s, 20, LIST_Y + 34, !strcmp(g_st.policy, "drop") ? tr("Default: everything is blocked.")
                                                                           : tr("Default: everything is allowed."), t->text_dim);
    }
    for (int i = 0; i < vis && g_scroll + i < count; i++) {
        const fw_line_t *r = rules_at(g_scroll + i);
        int32_t y = LIST_Y + i * ROW_H;
        int sel = r->id == g_sel;
        if (sel)        zui_fill_rect(s, 8, y, s->w - 26, ROW_H, t->title_top);
        else if (i & 1) zui_fill_rect(s, 8, y, s->w - 26, ROW_H, t->bg_deep);
        uint32_t c = !strncmp(r->text, "DROP", 4) ? t->error : (!strncmp(r->text, "LOG", 3) ? t->warn : t->ok);
        zui_fill_rect(s, 10, y + 4, 4, ROW_H - 8, c);
        zui_draw_text_clipped(s, 20, y + 2, s->w - 44, r->text, sel ? t->white : t->text, 0, t->bg);
    }
    zui_draw_scrollbar(s, s->w - 14, LIST_Y, vis * ROW_H, count, vis, g_scroll);
    zui_draw_text_clipped(s, 340, s->h - FOOT_H + 14, s->w - 348, g_msg, g_msg_bad ? t->error : t->text_dim, 0, t->bg);
}

static void draw_status(zui_surface_t *s, const zui_theme_t *t) {
    const struct { const char *label; unsigned v; } R[] = {
        { tr("Rule count"), g_st.rules }, { tr("Packets in"), g_st.in }, { tr("Packets out"), g_st.out },
        { tr("Blocked (in)"), g_st.dropped_in }, { tr("Blocked (out)"), g_st.dropped_out },
        { tr("Logged"), g_st.logged },
    };
    int drop = !strcmp(g_st.policy, "drop");
    zui_draw_text_over(s, 24, 60, tr("A packet that matches no rule is:"), t->text);
    zui_draw_text_over(s, 270, 60, drop ? tr("BLOCKED") : tr("ALLOWED"), drop ? t->error : t->ok);
    for (int i = 0; i < (int)(sizeof(R) / sizeof(R[0])); i++) {
        char num[16];
        snprintf(num, sizeof(num), "%u", R[i].v);
        zui_draw_text_over(s, 24, 92 + i * 22, R[i].label, t->text_dim);
        zui_draw_text_over(s, 270, 92 + i * 22, num, t->text);
    }
    zui_draw_text_clipped(s, 24, 290, s->w - 48, g_msg, g_msg_bad ? t->error : t->text_dim, 0, t->bg);
}

static void draw(zui_window_t *w) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &w->surf;
    layout(s);
    zui_clear(s, t->bg);
    zui_fill_rect(s, 0, 0, s->w, TOP_H, t->panel);
    zui_fill_rect(s, 0, TOP_H, s->w, 1, t->border);

    if (g_tab == TAB_LIST) draw_list(s, t);
    if (g_tab == TAB_STATUS) draw_status(s, t);
    if (g_tab == TAB_ADD) {
        for (int i = 0; i < T_COUNT; i++) {
            zui_draw_text_over(s, 20, g_box[i].y + 6, tr(BOX_LABEL[i]), t->text);
            zui_textbox_draw(s, &g_box[i]);
        }
        zui_draw_text_clipped(s, 140, 274, s->w - 150, g_msg, g_msg_bad ? t->error : t->ok, 0, t->bg);
    }

    for (int i = 0; i < TAB_COUNT; i++) g_btn[B_LIST + i].accent = g_tab == i;
    if (g_sel >= 0) g_btn[B_DEL].state &= ~ZUI_STATE_DISABLED;
    else            g_btn[B_DEL].state |= ZUI_STATE_DISABLED;
    if (rules_count()) g_btn[B_FLUSH].state &= ~ZUI_STATE_DISABLED;
    else               g_btn[B_FLUSH].state |= ZUI_STATE_DISABLED;
    g_btn[B_FLUSH].label  = g_confirm ? tr("Are you sure?") : tr("Delete all");
    g_btn[B_ACTION].label = tr(ACTIONS[g_action].label);
    g_btn[B_DIR].label    = tr(DIRS[g_dir].label);
    g_btn[B_PROTO].label  = tr(PROTOS[g_proto].label);
    g_btn[B_POLICY].label = !strcmp(g_st.policy, "drop") ? tr("Allow by default") : tr("Block by default");
    for (int i = 0; i < B_COUNT; i++)
        if (BTN_TAB[i] < 0 || BTN_TAB[i] == g_tab) zui_button_draw(s, &g_btn[i]);
    zui_win_present(w);
}

static void focus_box(int n) {
    for (int i = 0; i < T_COUNT; i++) {
        if (i == n) g_box[i].state |= ZUI_STATE_FOCUSED;
        else        g_box[i].state &= ~ZUI_STATE_FOCUSED;
    }
}

static void add_rule(void) {
    char a[256];
    /* IP boş bırakılırsa her adres; kutudaki boşluk başka bir seçenek gibi okunmasın */
    for (int i = 0; i < T_COUNT; i++)
        for (char *p = g_box[i].text; *p; p++)
            if (*p == ' ' || *p == '"') *p = '_';
    int n = snprintf(a, sizeof(a), "add %s %s %s %s", g_box[T_IP].text[0] ? g_box[T_IP].text : "any",
                     ACTIONS[g_action].word, DIRS[g_dir].word, PROTOS[g_proto].word);
    static const char *const KEY[T_COUNT] = { 0, "port=", "mac=", "name=" };
    for (int i = T_PORT; i < T_COUNT && n < (int)sizeof(a); i++)
        if (g_box[i].text[0]) n += snprintf(a + n, (int)sizeof(a) - n, " %s%s", KEY[i], g_box[i].text);
    if (run(a, tr("Rule added.")))
        for (int i = 0; i < T_COUNT; i++) zui_textbox_set(&g_box[i], "");
}

static void on_button(int b) {
    char cmd[32];
    if (b <= B_STATUS) { g_tab = b - B_LIST; g_msg[0] = '\0'; g_msg_bad = 0; refresh(); }
    switch (b) {
        case B_REFRESH: refresh(); strcpy(g_msg, tr("Refreshed.")); g_msg_bad = 0; break;
        case B_DEL:     snprintf(cmd, sizeof(cmd), "del %d", g_sel); run(cmd, tr("Rule deleted.")); break;
        case B_FLUSH:
            if (!g_confirm) { g_confirm = 1; return; }          /* ikinci tık onaydır */
            run("flush", tr("All rules deleted."));
            break;
        case B_ACTION:  g_action = (g_action + 1) % 3; break;
        case B_DIR:     g_dir = (g_dir + 1) % 3; break;
        case B_PROTO:   g_proto = (g_proto + 1) % 4; break;
        case B_ADD:     add_rule(); break;
        case B_POLICY:  run(!strcmp(g_st.policy, "drop") ? "policy allow" : "policy drop", tr("Default changed.")); break;
        case B_RESET:   run("reset", tr("Counters reset.")); break;
        default: break;
    }
    g_confirm = 0;
}

static int on_event(zui_window_t *w, const struct zx_event *ev) {
    int dirty = 0;
    if (ev->type == ZX_EV_RESIZE) { zui_win_remap(w); return 1; }
    if (g_tab == TAB_LIST) {
        int vis = rows_visible(&w->surf);
        if (ev->type == ZX_EV_MOUSE_WHEEL) { g_scroll += ev->a > 0 ? -2 : 2; dirty = 1; }
        if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && ev->y >= LIST_Y && ev->y < LIST_Y + vis * ROW_H) {
            int i = g_scroll + (ev->y - LIST_Y) / ROW_H;
            if (i < rules_count()) { g_sel = rules_at(i)->id; dirty = 1; }
        }
    }
    if (g_tab == TAB_ADD) {
        if (ev->type == ZX_EV_KEY_DOWN && ev->a == ZX_KEY_TAB) {
            int f = -1;
            for (int i = 0; i < T_COUNT; i++) if (g_box[i].state & ZUI_STATE_FOCUSED) f = i;
            focus_box((f + 1) % T_COUNT);
            return 1;
        }
        for (int i = 0; i < T_COUNT; i++) {
            int r = zui_textbox_event(&g_box[i], ev);
            if (r) dirty = 1;
            if (r == 2) { add_rule(); return 1; }
        }
    }
    for (int i = 0; i < B_COUNT; i++) {
        if (BTN_TAB[i] >= 0 && BTN_TAB[i] != g_tab) continue;
        int r = zui_button_event(&g_btn[i], ev);
        if (r) dirty = 1;
        if (r == 1) { on_button(i); break; }
    }
    return dirty;
}

static int self_test(void) {
    fw_status_t a, b;
    char msg[128], cmd[32];
    app_check(rules_status(&a) == 0 && rules_refresh() == (int)a.rules, "firewall: durum ve liste ayni sayiyi veriyor");
    app_check(rules_command("add 203.0.113.0/24 drop in tcp port=80-90 name=apptest", msg, sizeof(msg)) == 0,
              "firewall: kural eklendi");
    int id = -1;
    rules_refresh();
    for (int i = 0; i < rules_count(); i++) if (strstr(rules_at(i)->text, "[apptest]")) id = rules_at(i)->id;
    int k = rules_index(id);
    app_check(k >= 0 && strstr(rules_at(k)->text, "203.0.113.0/24") && strstr(rules_at(k)->text, "port:80-90"),
              "firewall: eklenen kural listede dogru");
    snprintf(cmd, sizeof(cmd), "del %d", id);
    app_check(id >= 0 && rules_command(cmd, msg, sizeof(msg)) == 0 && rules_status(&b) == 0 && b.rules == a.rules,
              "firewall: kural silindi");
    app_check(rules_command("add 1.2.3.4 dorp", msg, sizeof(msg)) < 0 && rules_status(&b) == 0 && b.rules == a.rules,
              "firewall: hatali secenek reddediliyor");
    return g_apptest_fail != 0;
}

/* Terminal ve telnetten "firewall list" gibi: pencere açmaz, komutu yürütüp çıktısını yazar */
static int command_line(int argc, char **argv) {
    static char out[8192];
    char cmd[256] = "firewall";
    int n = 8;
    for (int i = 1; i < argc && n < (int)sizeof(cmd); i++) n += snprintf(cmd + n, (int)sizeof(cmd) - n, " %s", argv[i]);
    if (n >= (int)sizeof(cmd) - 1) { printf("firewall: command too long\n"); return 1; }
    if (kctl(cmd, out, sizeof(out)) < 0) { printf("firewall: %s\n", strerror(errno)); return 1; }
    write(STDOUT, out, strlen(out));
    if (out[0] == '[') return 0;                      /* kural listesi */
    return strstr(out, "invalid") || strstr(out, "full") || strstr(out, "Usage") || strstr(out, "failed") ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (argc > 1) return command_line(argc, argv);

    strcpy(g_msg, tr("Ready."));
    zui_theme_load_cfg(ZUI_THEME_PATH);
    zui_window_t win;
    if (zui_win_open(&win, tr("ZeruX Firewall"), ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 640, 400, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("firewall: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(win.id, 520, 340);

    static const struct { int16_t x, y, w; const char *label; int accent; } B[B_COUNT] = {
        { 10, 7, 100, TR_N("Rules"), 0 }, { 118, 7, 110, TR_N("Add Rule"), 0 }, { 236, 7, 90, TR_N("Status"), 0 },
        { 10, 0, 90, TR_N("Refresh"), 0 }, { 108, 0, 90, TR_N("Delete"), 1 }, { 206, 0, 120, "", 0 },
        { 20, 220, 110, "", 0 }, { 138, 220, 150, "", 0 }, { 296, 220, 130, "", 0 }, { 20, 268, 110, TR_N("Add"), 1 },
        { 24, 244, 210, "", 0 }, { 244, 244, 160, TR_N("Reset counters"), 0 },
    };
    for (int i = 0; i < B_COUNT; i++) zui_button_init(&g_btn[i], i, B[i].x, B[i].y, B[i].w, 28, tr(B[i].label), B[i].accent);
    static const char *const HINT[T_COUNT] = { TR_N("192.168.1.50 or 10.0.0.0/8 (empty: all)"), TR_N("80 or 1000-2000 (empty: all)"),
                                               TR_N("02:00:00:00:00:01 (empty: all)"), TR_N("optional") };
    for (int i = 0; i < T_COUNT; i++) zui_textbox_init(&g_box[i], 120, 56 + i * 40, 480, 30, tr(HINT[i]));
    focus_box(T_IP);
    refresh();
    draw(&win);

    int last = uptime_ms();
    for (;;) {
        struct zx_event ev;
        int dirty = 0, r = zui_win_poll(&win, &ev, 250);
        if (r < 0 || (r == 1 && ev.type == ZX_EV_CLOSE)) break;
        if (r == 1) dirty = on_event(&win, &ev);
        if (uptime_ms() - last >= 2000) {               /* sayaçlar canlı kalsın */
            last = uptime_ms();
            if (g_tab != TAB_ADD) { refresh(); dirty = 1; }
        }
        if (dirty) draw(&win);
    }
    zui_win_close(&win);
    return 0;
}
