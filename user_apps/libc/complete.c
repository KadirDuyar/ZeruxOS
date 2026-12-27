/* =============================================================================
 * ZeruX OS — Tab ile tamamlama (bkz. complete.h)
 * File: user_apps/libc/complete.c
 * =============================================================================
 */
#include "complete.h"
#include "dirent.h"
#include "kctl.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include <sys/stat.h>

#define MAX_NAMES 512
#define POOL      16384

static char  g_pool[POOL];
static char *g_name[MAX_NAMES];
static int   g_used, g_count, g_dir;                /* g_dir: son eklenen bir klasör */

static char fold(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* a ile b'nin baştan kaç baytı aynı (harf büyüklüğüne bakmadan) */
static int common(const char *a, const char *b) {
    int n = 0;
    while (a[n] && fold(a[n]) == fold(b[n])) n++;
    return n;
}

static int before(const char *a, const char *b) {
    int n = common(a, b);
    return (unsigned char)fold(a[n]) < (unsigned char)fold(b[n]);
}

/* Aday, yazılanla (want) başlıyorsa sıralı listeye girer */
static void add(const char *name, const char *want) {
    int n = strlen(name), at = 0;
    if (common(want, name) != (int)strlen(want) || g_count == MAX_NAMES || g_used + n + 1 > POOL) return;
    while (at < g_count && before(g_name[at], name)) at++;
    if (at < g_count && !strcmp(g_name[at], name)) return;
    memmove(g_name + at + 1, g_name + at, sizeof(g_name[0]) * (g_count - at));
    g_name[at] = strcpy(g_pool + g_used, name);
    g_used += n + 1;
    g_count++;
}

static void add_commands(const char *want, const char *const *builtins) {
    static char help[6144];
    for (; builtins && *builtins; builtins++) add(*builtins, want);

    const char *path = getenv("PATH");
    char dir[PATH_MAX];
    for (path = path && *path ? path : "/disk/fat0/bin"; *path; path += *path == ':') {
        int n = 0;
        for (; *path && *path != ':'; path++) if (n < PATH_MAX - 1) dir[n++] = *path;
        dir[n] = '\0';
        int fd = open(dir, O_RDONLY);
        struct dirent *e;
        for (int i = 0; fd >= 0 && (e = readdir(fd, i)); i++) {
            int k = strlen(e->name);
            if (k < 5 || strcasecmp(e->name + k - 4, ".elf")) continue;
            e->name[k - 4] = '\0';
            add(e->name, want);
        }
        if (fd >= 0) close(fd);
    }

    /* Kernel komutları: "help" çıktısındaki "  ad   - açıklama" satırları. İzni olmayan program göremez */
    if (!help[0] && kctl("help", help, sizeof(help)) < 0) return;
    for (const char *l = help; l; l = strchr(l, '\n')) {
        while (*l == '\n') l++;
        char word[32];
        int n = 0;
        if (l[0] != ' ' || l[1] != ' ' || l[2] == ' ') continue;
        while (n < 31 && l[2 + n] > ' ') { word[n] = l[2 + n]; n++; }
        word[n] = '\0';
        if (n && strstr(l, " - ")) add(word, want);
    }
}

/* dir: "" ya da '/' ile biten yol */
static void add_files(const char *dir, const char *want, int only_dirs) {
    char full[PATH_MAX * 2];
    struct stat st;
    struct dirent *e;
    int d = strlen(dir), fd = open(d ? dir : getcwd(full, PATH_MAX) ? full : "/", O_RDONLY);
    if (fd < 0) return;
    for (int i = 0; (e = readdir(fd, i)); i++) {
        if (!e->name[0] || (e->name[0] == '.' && want[0] != '.') || !strcmp(e->name, ".") || !strcmp(e->name, "..")) continue;
        if (common(want, e->name) != (int)strlen(want) || d + (int)strlen(e->name) >= (int)sizeof(full)) continue;
        strcpy(full, dir);
        strcpy(full + d, e->name);
        int is_dir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
        if (only_dirs && !is_dir) continue;
        g_dir = is_dir;
        add(e->name, want);
    }
    close(fd);
}

int complete_line(char *buf, int32_t cap, int32_t *len, int32_t *cur, const char *const *builtins) {
    char word[PATH_MAX], first[8] = "", made[PATH_MAX * 2];
    int i = 0, start = 0, quoted = 0, index = -1;
    buf[*len] = '\0';
    g_count = g_used = g_dir = 0;

    for (;; i++) {                                   /* sözcük ayırma kuralı kabukla aynı */
        while (i < *cur && buf[i] == ' ') i++;
        index++;
        quoted = i < *cur && buf[i] == '"';
        start = i;
        if (quoted) i++;
        int from = i;
        while (i < *cur && buf[i] != (quoted ? '"' : ' ')) i++;
        if (i >= *cur) {
            if (i - from >= PATH_MAX) return 0;
            memcpy(word, buf + from, i - from);
            word[i - from] = '\0';
            break;
        }
        if (!index && i - from < (int)sizeof(first)) { memcpy(first, buf + from, i - from); first[i - from] = '\0'; }
    }

    char *name = word;                               /* son '/' sonrası */
    for (char *p = word; *p; p++) if (*p == '/') name = p + 1;
    char want[PATH_MAX];
    strcpy(want, name);
    *name = '\0';                                    /* word: klasör kısmı */
    if (!word[0] && (!index || (index == 1 && !strcmp(first, "sudo")))) {
        if (want[0]) add_commands(want, builtins);
    } else {
        add_files(word, want, !strcmp(first, "cd"));
    }
    if (!g_count) return 0;

    int same = strlen(g_name[0]);
    for (int k = 1; k < g_count; k++) { int c = common(g_name[0], g_name[k]); if (c < same) same = c; }
    while (same && ((unsigned char)g_name[0][same] & 0xC0) == 0x80) same--;           /* UTF-8 harfi bölünmesin */
    if (g_count > 1 && same <= (int)strlen(want)) return g_count;

    int o = 0;
    for (int k = 0; k < same; k++) quoted |= g_name[0][k] == ' ';
    if (quoted) made[o++] = '"';
    strcpy(made + o, word);
    o += strlen(word);
    if (o + same + 3 > (int)sizeof(made)) return 0;
    memcpy(made + o, g_name[0], same);
    o += same;
    if (g_count == 1) {
        if (g_dir) made[o++] = '/';                  /* tırnak açık kalır: içine devam edilebilir */
        else { if (quoted) made[o++] = '"'; made[o++] = ' '; }
    }
    int rest = *len - *cur;
    if (start + o + rest + 1 > cap) return 0;
    memmove(buf + start + o, buf + *cur, rest);
    memcpy(buf + start, made, o);
    *cur = start + o;
    *len = *cur + rest;
    buf[*len] = '\0';
    return g_count;
}

static int letters(const char *s) { int n = 0; for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80; return n; }

void complete_print(int cols, void (*put)(const char *s)) {
    int wide = 0;
    for (int i = 0; i < g_count; i++) { int n = letters(g_name[i]); if (n > wide) wide = n; }
    int per = cols / (wide + 2);
    if (per < 1) per = 1;
    for (int i = 0; i < g_count; i++) {
        int last = i % per == per - 1 || i == g_count - 1;
        put(g_name[i]);
        for (int k = letters(g_name[i]); !last && k < wide + 2; k++) put(" ");
        if (last) put("\n");
    }
}
