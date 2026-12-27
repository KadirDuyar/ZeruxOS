/* =============================================================================
 * ZeruX OS — Açılış yapılandırması (bkz. boot_cfg.h)
 * File: kernel/boot_cfg.c
 * =============================================================================
 */
#include "boot_cfg.h"
#include "klog.h"
#include "vfs.h"
#include <stdint.h>
#include <stddef.h>

#define BOOT_CFG_PATH "/disk/fat0/cfg/boot.cfg"
#define BOOT_CFG_MAX  16

static char g_text[1024];                  /* dosya içeriği; satırlar '\0' ile ayrılır */
static struct { const char *key, *val; } g_kv[BOOT_CFG_MAX];
static int g_count = 0;

static int str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

/* Baştaki ve sondaki boşlukları at; 'end' dizenin '\0' karakterini gösterir */
static char *trim(char *s, char *end) {
    while (end > s && is_blank(end[-1])) *--end = '\0';
    while (is_blank(*s)) s++;
    return s;
}

static void parse_line(char *line, char *end) {
    line = trim(line, end);
    if (*line == '\0' || *line == '#' || g_count >= BOOT_CFG_MAX) return;

    char *eq = line;
    while (*eq && *eq != '=') eq++;
    if (*eq != '=') {
        kwarn("boot", "boot.cfg: ignoring line without '=': %s", line);
        return;
    }
    char *val_end = eq;
    while (*val_end) val_end++;
    *eq = '\0';
    g_kv[g_count].key = trim(line, eq);
    g_kv[g_count].val = trim(eq + 1, val_end);
    g_count++;
}

void boot_cfg_load(void) {
    g_count = 0;

    int32_t fd = vfs_open(BOOT_CFG_PATH, 0);
    if (fd < 0) return;                    /* dosya isteğe bağlı */
    int32_t n = vfs_read(fd, g_text, sizeof(g_text) - 1);
    vfs_close(fd);
    if (n <= 0) return;
    g_text[n] = '\0';

    char *line = g_text;
    for (;;) {
        char *p = line;
        while (*p && *p != '\n') p++;
        int last = (*p == '\0');
        *p = '\0';
        parse_line(line, p);
        if (last) break;
        line = p + 1;
    }
    kinfo("boot", "%s: %d option(s)", BOOT_CFG_PATH, g_count);

    const char *level = boot_cfg_get("loglevel", NULL);
    if (level) {
        for (int i = LOG_ERR; i <= LOG_DEBUG; i++) {
            if (str_eq(level, klog_level_name(i))) klog_set_level(i);
        }
    }
}

const char *boot_cfg_get(const char *key, const char *def) {
    for (int i = 0; i < g_count; i++) {
        if (str_eq(g_kv[i].key, key)) return g_kv[i].val;
    }
    return def;
}

int boot_cfg_int(const char *key, int def) {
    const char *s = boot_cfg_get(key, NULL);
    if (!s || *s < '0' || *s > '9') return def;
    int v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}
