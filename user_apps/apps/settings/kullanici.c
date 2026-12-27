/* =============================================================================
 * ZeruX OS — Ayarlar: Kullanıcılar
 * File: user_apps/apps/settings/kullanici.c
 * =============================================================================
 * Hesap listesi; parola, yeni hesap, tür ve silme. Kurallar hesap.h'de ve kernel'dedir: burada
 * düğmeler yalnızca yapılamayacak işi göstermemek için kapanır. Terminalde aynısı: "ayar user".
 */
#include "settings.h"
#include "errno.h"
#include "hesap.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

#define LIST_Y 84
#define LIST_H 28
#define ROWS   7

enum { MODE_LIST, MODE_PASS, MODE_NEW, MODE_DELETE };
enum { B_PASS, B_NEW, B_ROL, B_DELETE, B_OK, B_CANCEL, B_KIND, B_COUNT };

static zui_button_t g_btn[B_COUNT];
static form_t       g_form;
static hesap_t      g_list[HESAP_MAX], g_me;
static char         g_state[HESAP_MAX];                      /* parola: '+' var, '-' yok, '?' görülemez */
static int          g_count, g_sel, g_top, g_mode, g_admin, g_new_rol, g_bad;
static char         g_note[128];

static void say(int bad, const char *text) { g_bad = bad; snprintf(g_note, sizeof(g_note), "%s", text); }

static void say_error(void) {
    say(1, errno == EEXIST ? tr("An account with this name already exists.") : errno == EINVAL ? tr("Start with a-z; use a-z 0-9 _ - and 15 letters at most.") :
           errno == EPERM ? tr("No permission; an administrator account is needed.") : errno == ENOSPC ? tr("There can be 16 accounts at most.") :
           errno == EACCES ? tr("The current password is wrong.") : errno == EAGAIN ? tr("Too many wrong passwords: wait a while.") :
           errno == HESAP_ENEED ? tr("Set a password first (to add accounts: for system).") : errno == HESAP_EKEEP ? tr("This account must have a password.") :
           errno == EBUSY ? tr("A signed-in account cannot be changed.") : strerror(errno));
}

static const char *kind_text(int rol) { return rol == ROL_SYSTEM ? tr("System") : rol == ROL_YONETICI ? tr("Administrator") : tr("Standard"); }
static int is_me(int i)               { return !strcmp(g_list[i].ad, g_me.ad); }

static void enable(int b, int on) {
    if (on) g_btn[b].state &= ~ZUI_STATE_DISABLED;
    else    g_btn[b].state |= ZUI_STATE_DISABLED;
}

static void refresh(void) {
    char was[ZX_USER_MAX];
    strcpy(was, g_count ? g_list[g_sel].ad : "");
    if (hesap_me(&g_me) < 0) { strcpy(g_me.ad, "?"); g_me.rol = ROL_KULLANICI; }
    g_admin = (sec_caps() & ZX_CAP_USERS) != 0;
    g_count = hesap_list(g_list, HESAP_MAX);
    g_sel = -1;
    for (int i = 0; i < g_count; i++) {
        if (!strcmp(g_list[i].ad, was)) g_sel = i;
        g_state[i] = !hesap_can_see(g_list[i].ad) ? '?' : hesap_has_password(g_list[i].ad) ? '+' : '-';
    }
    for (int i = 0; g_sel < 0 && i < g_count; i++) if (is_me(i)) g_sel = i;
    if (g_sel < 0) g_sel = 0;

    const hesap_t *h = &g_list[g_sel];
    enable(B_PASS, is_me(g_sel) || (g_admin && h->rol != ROL_SYSTEM));
    enable(B_NEW, g_admin && g_count < HESAP_MAX);
    enable(B_ROL, g_admin && h->rol != ROL_SYSTEM && !is_me(g_sel));
    enable(B_DELETE, g_admin && h->rol != ROL_SYSTEM && !is_me(g_sel));
    g_btn[B_ROL].label = h->rol == ROL_KULLANICI ? tr("Make admin") : tr("Make standard");
}

static void init(void) {
    static const struct { int x, w; const char *label; } B[B_COUNT] = {
        { 0, 86, TR_N("Password") }, { 94, 126, TR_N("New user") }, { 228, 118, "" }, { 354, 98, TR_N("Delete") },
        { 0, 110, TR_N("Save") }, { 122, 110, TR_N("Cancel") }, { 196, 256, "" },
    };
    for (int i = 0; i < B_COUNT; i++) zui_button_init(&g_btn[i], i, PAGE_X + B[i].x, 312, B[i].w, 30, tr(B[i].label), i == B_OK || i == B_NEW);
    g_mode = MODE_LIST;
    g_top = 0;
    g_note[0] = '\0';
    form_clear(&g_form, 0);
}

static void draw_list(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    for (int i = g_top; i < g_count && i < g_top + ROWS; i++) {
        int32_t y = LIST_Y + (i - g_top) * LIST_H;
        char kind[48];
        snprintf(kind, sizeof(kind), "%s%s", kind_text(g_list[i].rol), g_state[i] == '+' ? tr(", has a password") : g_state[i] == '-' ? tr(", no password") : "");
        if (i == g_sel) zui_fill_round_rect(s, PAGE_X, y, PAGE_W - 14, LIST_H - 3, 4, t->raised);
        zui_fill_circle(s, PAGE_X + 14, y + 12, 4, is_me(i) ? t->ok : t->border);
        zui_draw_text_over(s, PAGE_X + 28, y + 4, g_list[i].ad, i == g_sel ? t->white : t->text);
        zui_draw_text_over(s, PAGE_X + 196, y + 4, kind, t->text_dim);
    }
    zui_draw_scrollbar(s, PAGE_X + PAGE_W - 8, LIST_Y, ROWS * LIST_H, g_count, ROWS, g_top);
}

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    char line[128];
    snprintf(line, sizeof(line), tr("Signed in: %s (%s)"), g_me.ad, kind_text(g_me.rol));
    status(s, t->ok, line);
    int from = g_mode == MODE_LIST ? B_PASS : B_OK, to = g_mode == MODE_LIST ? B_DELETE : g_mode == MODE_NEW ? B_KIND : B_CANCEL;
    if (g_mode == MODE_LIST) draw_list(s);
    if (g_mode == MODE_PASS) {
        snprintf(line, sizeof(line), tr("%s: leave empty for no password."), g_list[g_sel].ad);
        zui_draw_text_over(s, PAGE_X, 92, line, t->text);
    }
    if (g_mode == MODE_DELETE) {
        snprintf(line, sizeof(line), tr("Delete the account %s?"), g_list[g_sel].ad);
        zui_draw_text_over(s, PAGE_X, 100, line, t->text);
        snprintf(line, sizeof(line), tr("Its files stay in /disk/fat0/users/%s."), g_list[g_sel].ad);
        zui_draw_text_over(s, PAGE_X, 126, line, t->text_dim);
    }
    if (g_mode == MODE_NEW) {
        zui_draw_text_over(s, PAGE_X, g_btn[B_KIND].y + 7, tr("Account type"), t->text_dim);
        g_btn[B_KIND].label = kind_text(g_new_rol);
    }
    form_draw(s, &g_form);
    for (int i = from; i <= to; i++) zui_button_draw(s, &g_btn[i]);
    note(s, g_note[0] ? g_note : g_mode == MODE_NEW ? tr("Click the account type to change it.") : g_admin ? "" : g_me.rol == ROL_YONETICI ? tr("For other accounts: As administrator.") : tr("Only an administrator can change other accounts."),
         g_bad ? t->warn : g_note[0] ? t->ok : t->text_dim);
}

/* ── İşlemler ───────────────────────────────────────────────────────────── */

static void open_mode(int mode) {
    g_mode = mode;
    g_note[0] = '\0';
    g_btn[B_OK].label = mode == MODE_DELETE ? tr("Delete") : mode == MODE_NEW ? tr("Create") : tr("Save");
    form_clear(&g_form, mode == MODE_NEW ? 92 : 124);
    if (mode == MODE_NEW) {
        g_new_rol = ROL_KULLANICI;
        form_add(&g_form, tr("Name"), tr("e.g. ali"), 0, "");
    }
    if (mode == MODE_PASS && is_me(g_sel) && g_state[g_sel] == '+') form_add(&g_form, tr("Current password"), "", 1, "");
    if (mode == MODE_PASS || mode == MODE_NEW) {
        form_add(&g_form, tr("New password"), tr("empty: no password"), 1, "");
        form_add(&g_form, tr("Again"), "", 1, "");
    }
    g_btn[B_KIND].y = 92 + 3 * FORM_STEP;
}

static void leave(void) {
    char keep[sizeof(g_note)];
    strcpy(keep, g_note);
    open_mode(MODE_LIST);                                    /* parola kutuları bellekten de silinir */
    strcpy(g_note, keep);
    refresh();
}

static void apply(void) {
    char ad[ZX_USER_MAX];
    const zui_textbox_t *b = g_form.box;
    int n = g_form.n;
    snprintf(ad, sizeof(ad), "%s", g_list[g_sel].ad);
    if (n >= 2 && strcmp(b[n - 2].text, b[n - 1].text)) { say(1, tr("The passwords do not match.")); return; }
    if (n >= 2 && b[n - 1].len >= HESAP_PASS_MAX) { say(1, tr("Password too long: 63 characters at most.")); return; }
    if (g_mode == MODE_DELETE) {
        if (hesap_remove(ad) < 0) { say_error(); return; }
        say(0, tr("Account deleted."));
    } else if (g_mode == MODE_NEW) {
        if (!hesap_name_ok(b[0].text)) { errno = EINVAL; say_error(); return; }
        if (g_new_rol == ROL_YONETICI && !b[1].text[0]) { say(1, tr("An administrator account must have a password.")); return; }
        if (hesap_add(b[0].text, g_new_rol) < 0) { say_error(); return; }
        if (b[1].text[0] && hesap_password(b[0].text, b[1].text) < 0) say(1, tr("The account was created, but its password was not saved."));
        else say(0, tr("Account created. Sign out to choose it."));
    } else {
        int own = !(sec_caps() & ZX_CAP_USERS);              /* kendi parolası: eskisini sudo denetler */
        if (!own && n == 3 && !hesap_check(ad, b[0].text)) { sleep(1000); say(1, tr("The current password is wrong.")); return; }
        if ((own ? hesap_password_own(n == 3 ? b[0].text : "", b[n - 2].text) : hesap_password(ad, b[n - 2].text)) < 0) { say_error(); return; }
        say(0, b[n - 2].text[0] ? tr("Password changed.") : tr("Password removed."));
    }
    leave();
}

static void click(int b) {
    switch (b) {
        case B_PASS:   open_mode(MODE_PASS); break;
        case B_NEW:    open_mode(MODE_NEW); break;
        case B_DELETE: open_mode(MODE_DELETE); break;
        case B_ROL:
            if (hesap_set_rol(g_list[g_sel].ad, g_list[g_sel].rol == ROL_KULLANICI ? ROL_YONETICI : ROL_KULLANICI) < 0) say_error();
            else say(0, tr("Account type changed; applies at the next sign-in."));
            refresh();
            break;
        case B_KIND:   g_new_rol = g_new_rol == ROL_KULLANICI ? ROL_YONETICI : ROL_KULLANICI; break;
        case B_OK:     apply(); break;
        default:       g_note[0] = '\0'; leave(); break;
    }
}

static int event(const struct zx_event *ev) {
    int dirty = 0;
    if (g_mode == MODE_LIST) {
        int i = g_top + (ev->y - LIST_Y) / LIST_H;
        if (ev->type == ZX_EV_MOUSE_DOWN && ev->a == ZX_BTN_LEFT && ev->x >= PAGE_X && ev->y >= LIST_Y && ev->y < LIST_Y + ROWS * LIST_H && i < g_count) {
            g_sel = i;
            g_note[0] = '\0';
            refresh();
            return 1;
        }
        if (ev->type == ZX_EV_MOUSE_WHEEL) {
            g_top += ev->a > 0 ? -1 : 1;
            if (g_top > g_count - ROWS) g_top = g_count - ROWS;
            if (g_top < 0) g_top = 0;
            return 1;
        }
    } else {
        if (ev->type == ZX_EV_KEY_DOWN && ev->a == ZX_KEY_ESC) { click(B_CANCEL); return 1; }
        int r = form_event(&g_form, ev);
        if (r == 2) apply();
        if (r && ev->type == ZX_EV_KEY_DOWN) return 1;
        dirty = r != 0;                                      /* kutudan çıkaran tık düğmeye de ulaşmalı */
    }
    int from = g_mode == MODE_LIST ? B_PASS : B_OK, to = g_mode == MODE_LIST ? B_DELETE : g_mode == MODE_NEW ? B_KIND : B_CANCEL;
    for (int i = from; i <= to; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        if (b == 1) { click(i); return 1; }                  /* kip değişmiş olabilir */
        dirty |= b != 0;
    }
    return dirty;
}

const page_t PAGE_USERS = { "kullanici", TR_N("Users"), init, refresh, draw, event };
