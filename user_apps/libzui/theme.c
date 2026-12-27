/* =============================================================================
 * ZeruX OS — libzui Tema Yönetimi (tek kaynak)
 * File: user_apps/libzui/theme.c
 * =============================================================================
 */
#include "zui.h"
#include "syscall.h"
#include "string.h"

static zui_theme_t g_theme;
static int g_init = 0;

static void apply_defaults(zui_theme_t *t) {
    t->black      = 0x000000u;
    t->bg_deep    = 0x06101Cu;
    t->bg         = 0x0B1A2Bu;
    t->panel      = 0x10233Bu;
    t->raised     = 0x1C3F5Eu;
    t->border     = 0x2A5C80u;
    t->accent     = 0x35B4E6u;
    t->accent_hi  = 0x6FF3FAu;
    t->title_top  = 0x2383CFu;
    t->title_bot  = 0x1B44CFu;
    t->text       = 0xE4EEF7u;
    t->text_dim   = 0x8FA9C0u;
    t->white      = 0xFFFFFFu;
    t->ok         = 0x3DDC97u;
    t->warn       = 0xFFC857u;
    t->error      = 0xFF6B81u;
    t->close      = 0xC8364Bu;
    t->radius     = 6;
    t->pad        = 8;
    t->font_w     = 8;
    t->font_h     = 16;
    t->titlebar_h = 24;
    t->taskbar_h  = 36;
    t->border_w   = 1;
}

const zui_theme_t *zui_theme_get(void) {
    if (!g_init) { apply_defaults(&g_theme); g_init = 1; }
    return &g_theme;
}

void zui_theme_reset(void) {
    apply_defaults(&g_theme);
    g_init = 1;
}

void zui_theme_set(const zui_theme_t *t) {
    if (!t) return;
    g_theme = *t;
    g_init = 1;
}

static int parse_hex(const char *s, uint32_t *out) {
    if (!s || !*s) return 0;
    if (s[0] == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    uint32_t v = 0;
    int digits = 0;
    while (*s) {
        char c = *s;
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(10 + c - 'A');
        else if (c == '\r' || c == '\n' || c == ' ' || c == '\t') break;
        else return 0;
        if (++digits > 8) return 0;
        v = (v << 4) | d;
        s++;
    }
    if (digits < 6) return 0;
    *out = v & 0x00FFFFFFu;
    return 1;
}

static int parse_int_val(const char *s, int32_t minv, int32_t maxv, int32_t *out) {
    int32_t v = 0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        if (++digits > 4) return 0;
        s++;
    }
    if (digits == 0 || v < minv || v > maxv) return 0;
    *out = v;
    return 1;
}

/* theme.cfg okuyucu: eksik/bozuk dosya varsayılan temayı bozmaz */
int zui_theme_load_cfg(const char *path) {
    if (!g_init) { apply_defaults(&g_theme); g_init = 1; }
    if (!path) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;

    char buf[1024];
    int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';

    zui_theme_t tmp = g_theme;
    int applied = 0;
    char *p = buf;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char *line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        if (*p) *p++ = '\0';
        if (line[0] == '#' || line[0] == ';') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = '\0';
        uint32_t col;
        int32_t iv;
        if (!strcmp(line, "bg_deep") && parse_hex(eq, &col))         { tmp.bg_deep = col; applied++; }
        else if (!strcmp(line, "bg") && parse_hex(eq, &col))         { tmp.bg = col; applied++; }
        else if (!strcmp(line, "panel") && parse_hex(eq, &col))      { tmp.panel = col; applied++; }
        else if (!strcmp(line, "raised") && parse_hex(eq, &col))     { tmp.raised = col; applied++; }
        else if (!strcmp(line, "border") && parse_hex(eq, &col))     { tmp.border = col; applied++; }
        else if (!strcmp(line, "accent") && parse_hex(eq, &col))     { tmp.accent = col; applied++; }
        else if (!strcmp(line, "accent_hi") && parse_hex(eq, &col))  { tmp.accent_hi = col; applied++; }
        else if (!strcmp(line, "title_top") && parse_hex(eq, &col))  { tmp.title_top = col; applied++; }
        else if (!strcmp(line, "title_bot") && parse_hex(eq, &col))  { tmp.title_bot = col; applied++; }
        else if (!strcmp(line, "text") && parse_hex(eq, &col))       { tmp.text = col; applied++; }
        else if (!strcmp(line, "text_dim") && parse_hex(eq, &col))   { tmp.text_dim = col; applied++; }
        else if (!strcmp(line, "ok") && parse_hex(eq, &col))         { tmp.ok = col; applied++; }
        else if (!strcmp(line, "warn") && parse_hex(eq, &col))       { tmp.warn = col; applied++; }
        else if (!strcmp(line, "error") && parse_hex(eq, &col))      { tmp.error = col; applied++; }
        else if (!strcmp(line, "radius") && parse_int_val(eq, 0, 16, &iv)) { tmp.radius = iv; applied++; }
        else if (!strcmp(line, "pad") && parse_int_val(eq, 2, 24, &iv))    { tmp.pad = iv; applied++; }
    }
    if (applied > 0) g_theme = tmp;
    return applied > 0 ? 0 : -1;
}
