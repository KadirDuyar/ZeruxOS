/* =============================================================================
 * ZeruX OS — Ayarlar: Güvenlik
 * File: user_apps/apps/settings/guvenlik.c
 * =============================================================================
 * Yalnızca system değiştirir. Terminalde aynısı: "config console.password yes".
 */
#include "settings.h"
#include "errno.h"
#include "hesap.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

static zui_button_t g_btn;
static int          g_lock, g_admin, g_bad;
static char         g_note[128];

static void init(void) {
    zui_button_init(&g_btn, 0, PAGE_X + PAGE_W - 90, 81, 90, 30, "", 0);
    g_note[0] = '\0';
}

static void refresh(void) {
    g_admin = (sec_caps() & ZX_CAP_USERS) != 0;
    g_lock  = console_lock();
    g_btn.label = g_lock > 0 ? tr("Turn off") : tr("Turn on");
    if (g_admin) g_btn.state &= ~ZUI_STATE_DISABLED;
    else         g_btn.state |= ZUI_STATE_DISABLED;
}

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    status(s, g_lock > 0 ? t->ok : t->text_dim, g_lock > 0 ? tr("The serial console asks for a password") : g_lock < 0 ? tr("Only system can see the state") : tr("The serial console does not ask for a password"));
    zui_draw_text_over(s, PAGE_X, 88, tr("Serial console (UART)"), t->white);
    zui_draw_text_over(s, PAGE_X + 288, 88, g_lock > 0 ? tr("on") : g_lock < 0 ? "-" : tr("off"), g_lock > 0 ? t->ok : t->text_dim);
    zui_button_draw(s, &g_btn);
    zui_draw_text_over(s, PAGE_X, 120, tr("When on, it asks for the system password. It locks"), t->text_dim);
    zui_draw_text_over(s, PAGE_X, 140, tr("again after 10 idle minutes or when you type \"lock\"."), t->text_dim);
    zui_draw_text_over(s, PAGE_X, 184, tr("Disk encryption"), t->text_dim);
    zui_draw_text_over(s, PAGE_X + 288, 184, tr("not available yet"), t->text_dim);
    note(s, g_note[0] ? g_note : g_admin ? "" : tr("Only system can change this."), g_note[0] ? g_bad ? t->warn : t->ok : t->text_dim);
}

static int event(const struct zx_event *ev) {
    int b = zui_button_event(&g_btn, ev);
    if (b == 1) {
        g_bad = console_lock_set(g_lock <= 0) < 0;
        snprintf(g_note, sizeof(g_note), "%s", !g_bad ? g_lock > 0 ? tr("Turned off.") : tr("Turned on: the next console command needs the password.") :
                 errno == HESAP_ENEED ? tr("Set a password for system first (Users).") : strerror(errno));
        refresh();
    }
    return b != 0;
}

const page_t PAGE_SECURITY = { "security", TR_N("Security"), init, refresh, draw, event };
