/* =============================================================================
 * ZeruX OS — Ayarlar: alt alta metin kutularından form
 * File: user_apps/apps/settings/form.c
 * =============================================================================
 */
#include "settings.h"

#define BOX_X (PAGE_X + 196)
#define BOX_H 26

void form_clear(form_t *f, int32_t y) { f->n = 0; f->y = y; }

void form_add(form_t *f, const char *label, const char *hint, int secret, const char *text) {
    if (f->n == FORM_MAX) return;
    zui_textbox_t *b = &f->box[f->n];
    f->label[f->n] = label;
    zui_textbox_init(b, BOX_X, f->y + f->n * FORM_STEP, PAGE_X + PAGE_W - BOX_X, BOX_H, hint);
    zui_textbox_set(b, text);
    b->secret = secret;
    if (!f->n++) b->state = ZUI_STATE_FOCUSED;
}

void form_draw(zui_surface_t *s, const form_t *f) {
    for (int i = 0; i < f->n; i++) {
        zui_draw_text_over(s, PAGE_X, f->box[i].y + 5, f->label[i], zui_theme_get()->text_dim);
        zui_textbox_draw(s, &f->box[i]);
    }
}

int form_event(form_t *f, const struct zx_event *ev) {
    int at = 0, r = 0;
    while (at < f->n && !(f->box[at].state & ZUI_STATE_FOCUSED)) at++;
    if (ev->type == ZX_EV_KEY_DOWN && f->n) {
        int step = ev->a == ZX_KEY_TAB ? (ev->mods & ZX_MOD_SHIFT ? -1 : 1) : ev->a == ZX_KEY_DOWN ? 1 : ev->a == ZX_KEY_UP ? -1 : 0;
        if (!step) return at < f->n ? zui_textbox_event(&f->box[at], ev) : ev->a == ZX_KEY_ENTER ? 2 : 0;
        if (at < f->n) f->box[at].state &= ~ZUI_STATE_FOCUSED;
        else at = step > 0 ? -1 : 0;
        f->box[(at + step + f->n) % f->n].state |= ZUI_STATE_FOCUSED;
        return 1;
    }
    for (int i = 0; i < f->n; i++) r |= zui_textbox_event(&f->box[i], ev);
    return r != 0;
}
