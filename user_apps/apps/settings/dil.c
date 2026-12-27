/* =============================================================================
 * ZeruX OS — Ayarlar: Dil
 * File: user_apps/apps/settings/dil.c
 * =============================================================================
 * Sistemin arayüz dili (cfg/lang.cfg). Terminalde aynısı: "config language tr".
 */
#include "settings.h"
#include "errno.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"

#define LANG_MAX 4

static zui_button_t g_btn[LANG_MAX];
static int          g_count, g_admin;
static const char  *g_bad;

static void init(void) {
    g_bad = 0;
    for (g_count = 0; g_count < LANG_MAX && LANGS[g_count].code; g_count++)
        zui_button_init(&g_btn[g_count], g_count, PAGE_X, 96 + g_count * 42, 200, 32, LANGS[g_count].name,
                        !strcmp(LANGS[g_count].code, lang_code()));
}

static void refresh(void) {
    g_admin = (sec_caps() & ZX_CAP_USERS) != 0;
    for (int i = 0; i < g_count; i++) {
        if (g_admin) g_btn[i].state &= ~ZUI_STATE_DISABLED;
        else         g_btn[i].state |= ZUI_STATE_DISABLED;
    }
}

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    for (int i = 0; i < g_count; i++) if (!strcmp(LANGS[i].code, lang_code())) status(s, t->ok, LANGS[i].name);
    for (int i = 0; i < g_count; i++) zui_button_draw(s, &g_btn[i]);
    zui_draw_text_over(s, PAGE_X, 196, tr("Applies to every account."), t->text_dim);
    zui_draw_text_over(s, PAGE_X, 216, tr("The desktop and open programs change"), t->text_dim);
    zui_draw_text_over(s, PAGE_X, 236, tr("after you sign out and sign in again."), t->text_dim);
    note(s, g_bad ? g_bad : g_admin ? "" : tr("Only an administrator can change this."), g_bad ? t->warn : t->text_dim);
}

static int event(const struct zx_event *ev) {
    int dirty = 0;
    for (int i = 0; i < g_count; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        dirty |= b != 0;
        if (b != 1 || !strcmp(LANGS[i].code, lang_code())) continue;
        if (lang_set(LANGS[i].code) == 0) reopen();
        else g_bad = strerror(errno);
    }
    return dirty;
}

const page_t PAGE_LANG = { "language", TR_N("Language"), init, refresh, draw, event };
