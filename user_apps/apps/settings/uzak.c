/* =============================================================================
 * ZeruX OS — Ayarlar: Uzak bağlantı
 * File: user_apps/apps/settings/uzak.c
 * =============================================================================
 * Telnet ve FTP'yi açar, kapatır. Dosya cfg/uzak.cfg'dir, init bir saniye içinde uygular.
 * Terminalde aynısı: "config remote.telnet yes". Parola hesabın kendi parolasıdır.
 */
#include "settings.h"
#include "errno.h"
#include "hesap.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"

#define ROW_Y(i) (124 + (i) * 40)

static zui_button_t g_btn[REMOTE_COUNT];
static net_info_t   g_net;
static int          g_on[REMOTE_COUNT], g_runs[REMOTE_COUNT], g_admin, g_bad;
static char         g_users[96], g_note[128];

static void init(void) {
    for (int i = 0; i < REMOTE_COUNT; i++) zui_button_init(&g_btn[i], i, PAGE_X + PAGE_W - 90, ROW_Y(i) - 7, 90, 30, "", 0);
    g_note[0] = '\0';
}

static void refresh(void) {
    net_info(&g_net);
    g_admin = (sec_caps() & ZX_CAP_NETWORK) != 0;
    for (int i = 0; i < REMOTE_COUNT; i++) {
        g_on[i] = remote_on(i);
        g_runs[i] = remote_running(i);
        g_btn[i].label = g_on[i] ? tr("Turn off") : tr("Turn on");
        if (g_admin) g_btn[i].state &= ~ZUI_STATE_DISABLED;
        else         g_btn[i].state |= ZUI_STATE_DISABLED;
    }
    hesap_t list[HESAP_MAX];
    int n = hesap_list(list, HESAP_MAX), o = 0;
    g_users[0] = '\0';
    for (int i = 0; i < n; i++) {
        if (!hesap_can_see(list[i].ad) || !hesap_direct(list[i].ad) || !hesap_has_password(list[i].ad) || o + ZX_USER_MAX + 2 > (int)sizeof(g_users)) continue;
        o += snprintf(g_users + o, sizeof(g_users) - o, "%s%s", o ? ", " : "", list[i].ad);
    }
}

static void draw(zui_surface_t *s) {
    static const struct { const char *name, *text; } R[REMOTE_COUNT] = { { "Telnet", "terminal, port 23" }, { "FTP", TR_N("files, port 2121 (admin)") } };
    const zui_theme_t *t = zui_theme_get();
    char line[64];
    int any = g_runs[REMOTE_TELNET] || g_runs[REMOTE_FTP];
    status(s, any ? t->ok : t->text_dim, any ? tr("Remote access is on") : tr("Remote access is off"));
    row(s, 88, tr("This computer's address"), g_net.up ? g_net.ip : "-");
    for (int i = 0; i < REMOTE_COUNT; i++) {
        snprintf(line, sizeof(line), "%s", g_on[i] == g_runs[i] ? (g_on[i] ? tr("on") : tr("off")) : g_on[i] ? tr("starting...") : tr("stopping..."));
        zui_draw_text_over(s, PAGE_X, ROW_Y(i), R[i].name, t->white);
        zui_draw_text_over(s, PAGE_X + 56, ROW_Y(i), tr(R[i].text), t->text_dim);
        zui_draw_text_over(s, PAGE_X + 288, ROW_Y(i), line, g_runs[i] ? t->ok : t->text_dim);
        zui_button_draw(s, &g_btn[i]);
    }
    zui_draw_text_over(s, PAGE_X, ROW_Y(REMOTE_COUNT), "SSH", t->text_dim);
    zui_draw_text_over(s, PAGE_X + 56, ROW_Y(REMOTE_COUNT), tr("encrypted: not available yet"), t->text_dim);

    zui_draw_text_over(s, PAGE_X, 256, tr("Allowed accounts"), t->text_dim);
    zui_draw_text_clipped(s, PAGE_X + 196, 256, PAGE_W - 196, !g_admin ? "-" : g_users[0] ? g_users : tr("none: no account has a password"), t->text, 0, 0);
    zui_draw_text_over(s, PAGE_X, 284, tr("Sign in with the account's own password."), t->text_dim);
    zui_draw_text_over(s, PAGE_X, 308, tr("Telnet and FTP are not encrypted: use a trusted network."), t->warn);
    note(s, g_note[0] ? g_note : g_admin ? "" : tr("Only an administrator can change this."), g_note[0] ? g_bad ? t->warn : t->ok : t->text_dim);
}

static void toggle(int i) {
    const char *bad = remote_set(i, !g_on[i], hesap_remote_ready(i == REMOTE_FTP));
    g_bad = bad != 0;
    snprintf(g_note, sizeof(g_note), "%s", bad ? bad : g_on[i] ? tr("Turned off; open sessions end too.") : tr("Turning on."));
    refresh();
}

static int event(const struct zx_event *ev) {
    int dirty = 0;
    for (int i = 0; i < REMOTE_COUNT; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        if (b == 1) toggle(i);
        dirty |= b != 0;
    }
    return dirty;
}

const page_t PAGE_REMOTE = { "remote", TR_N("Remote access"), init, refresh, draw, event };
