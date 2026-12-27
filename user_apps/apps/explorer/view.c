/* =============================================================================
 * ZeruX OS — Dosya Gezgini: metin önizleme
 * File: user_apps/apps/explorer/view.c
 * =============================================================================
 */
#include "view.h"
#include "files.h"
#include "stdlib.h"
#include "string.h"
#include "sys/stat.h"

#define TEXT_MAX 65536                  /* büyük dosyanın yalnızca başı gösterilir */

static char *g_text;
static int   g_top;                     /* ilk görünen satır */

int view_active(void) { return g_text != 0; }

void view_close(void) {
    free(g_text);
    g_text = 0;
    g_top = 0;
}

int view_open(const char *path) {
    view_close();
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    if (!S_ISREG(st.st_mode)) { errno = EINVAL; return -1; }    /* aygıt okumak pencereyi dondurabilir */
    int fd = open(path, O_RDONLY), n = 0, r = 0;
    if (fd < 0) return -1;
    char *buf = malloc(TEXT_MAX + 1);
    if (!buf) { close(fd); errno = ENOMEM; return -1; }
    while (n < TEXT_MAX && (r = read(fd, buf + n, TEXT_MAX - n)) > 0) n += r;
    close(fd);
    if (r < 0 && n == 0) { free(buf); return -1; }
    for (int i = 0; i < n; i++) {                       /* ikili dosya da güvenle gösterilsin */
        unsigned char c = (unsigned char)buf[i];
        if (c == '\t' || c == '\r') buf[i] = ' ';
        else if (c < 32 && c != '\n') buf[i] = '.';
    }
    buf[n] = '\0';
    g_text = buf;
    return 0;
}

void view_scroll(int lines) {
    if (!g_text) return;
    int total = 1;
    for (const char *p = g_text; *p; p++) if (*p == '\n') total++;
    g_top += lines;
    if (g_top >= total) g_top = total - 1;
    if (g_top < 0) g_top = 0;
}

void view_draw(zui_surface_t *s, int32_t x, int32_t y, int32_t w, int32_t h) {
    const zui_theme_t *t = zui_theme_get();
    zui_fill_rect(s, x, y, w, h, t->bg_deep);
    const char *p = g_text;
    for (int skip = g_top; skip > 0 && p; skip--) { p = strchr(p, '\n'); if (p) p++; }
    for (int32_t ty = y + 4; p && *p && ty + 16 <= y + h; ty += 16) {
        zui_draw_text_clipped(s, x + 8, ty, w - 16, p, t->text, 0, t->bg_deep);
        p = strchr(p, '\n');
        if (p) p++;
    }
}
