/* =============================================================================
 * ZeruX OS — Masaüstü: ekran görüntüsü
 * File: user_apps/apps/desktop/shot.c
 * =============================================================================
 * PrtSc bütün ekranı, Alt+PrtSc öndeki pencereyi kullanıcının pictures klasörüne PNG olarak yazar.
 * Ekranı yalnızca ZX_CAP_UI_SYSTEM olan program okuyabilir; oturum açılmadan masaüstü çalışmadığı
 * için giriş ekranında tuş bir şey yapmaz.
 */
#include "shell.h"
#include "errno.h"
#include "files.h"
#include "stdio.h"
#include "string.h"
#include "sys/stat.h"

/* r'yi ekranın içine kırpar; geriye bir şey kalmazsa 0 */
int shot_clip(struct zx_rect *r, int32_t sw, int32_t sh) {
    int32_t x1 = r->x + r->w < sw ? r->x + r->w : sw, y1 = r->y + r->h < sh ? r->y + r->h : sh;
    if (r->x < 0) r->x = 0;
    if (r->y < 0) r->y = 0;
    r->w = x1 - r->x;
    r->h = y1 - r->y;
    return r->w > 0 && r->h > 0;
}

int shot_take(int window) {
    struct zx_screen_info scr;
    struct zx_win_info info;
    if (zwin_get_screen(&scr) < 0) return -1;
    struct zx_rect all = { 0, 0, (int32_t)scr.width, (int32_t)scr.height };
    struct zx_grab g = { .rect = all };
    int id = window ? zwin_get_focused() : -1;
    if (id >= 0 && zwin_get_info(id, &info) == 0 && info.layer == ZX_WIN_LAYER_NORMAL) {
        g.rect = (struct zx_rect){ info.x, info.y, info.w, info.h };
        if (!shot_clip(&g.rect, all.w, all.h)) g.rect = all;
    }

    char dir[ZX_PATH_MAX], name[48], path[ZX_PATH_MAX];
    uint16_t t[7] = { 0 };
    syscall2(ZX_SYS_TIME, 1, (intptr_t)t);
    snprintf(name, sizeof(name), "screenshot-%u-%02u-%02u-%02u%02u%02u.png", t[0], t[1], t[2], t[3], t[4], t[5]);
    path_home("pictures", dir);
    struct stat st;
    if (stat(dir, &st) < 0) mkdir(dir);
    if (files_free_name(dir, name, path) < 0) return -1;

    zui_surface_t *s = zui_image_create(g.rect.w, g.rect.h);
    if (!s) { errno = ENOMEM; return -1; }
    g.pixels = (uintptr_t)s->pixels;
    int r = zwin_grab(&g) < 0 ? -1 : zui_png_save(path, s), e = errno;
    zui_image_destroy(s);
    errno = e;
    return r;
}
