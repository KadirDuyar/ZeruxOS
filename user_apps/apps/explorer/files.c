/* =============================================================================
 * ZeruX OS — Dosya Gezgini: dosya işlemleri
 * File: user_apps/apps/explorer/files.c
 * =============================================================================
 */
#include "files.h"
#include "dirent.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "sys/stat.h"

#define MAX_DEPTH 16             /* iç içe klasör: yığın ve fd tablosu sınırlı */

static ex_file_t g_file[EX_MAX_FILES];
static int       g_count;

/* ── Yollar ─────────────────────────────────────────────────────────────── */

/* Kırpılmış bir yol başka bir dosyayı gösterebilir: sığmazsa hata */
int path_join(const char *dir, const char *name, char *out) {
    int n = snprintf(out, ZX_PATH_MAX, "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", name);
    if (n < ZX_PATH_MAX) return 0;
    out[0] = '\0';
    errno = ENAMETOOLONG;
    return -1;
}

void path_parent(const char *path, char *out) {
    strncpy(out, path, ZX_PATH_MAX);
    char *s = strrchr(out, '/');
    if (!s || s == out) strcpy(out, "/");
    else *s = '\0';
}

const char *path_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

int path_has_ext(const char *name, const char *ext) {
    const char *dot = strrchr(name, '.');
    return dot && !strcasecmp(dot + 1, ext);
}

/* child, dir'in kendisi ya da altında mı? (FAT32 büyük/küçük harf ayırmaz) */
static int path_inside(const char *dir, const char *child) {
    while (*dir && toupper(*dir) == toupper(*child)) { dir++; child++; }
    return *dir == '\0' && (*child == '\0' || *child == '/');
}

/* ── Listeleme ──────────────────────────────────────────────────────────── */

static int is_dot(const char *n) { return !strcmp(n, ".") || !strcmp(n, ".."); }

static int before(const ex_file_t *a, const ex_file_t *b) {
    if (a->is_dir != b->is_dir) return a->is_dir;
    return strcasecmp(a->name, b->name) < 0;
}

int files_list(const char *dir) {
    int fd = open(dir, O_RDONLY);
    if (fd < 0) return -1;
    g_count = 0;
    struct dirent *de;
    for (int i = 0; g_count < EX_MAX_FILES && (de = readdir(fd, i)) != 0; i++) {
        if (is_dot(de->name)) continue;
        ex_file_t f;
        char path[ZX_PATH_MAX];
        struct stat st;
        strncpy(f.name, de->name, sizeof(f.name));
        int ok = path_join(dir, f.name, path) == 0 && stat(path, &st) == 0;
        f.is_dir = ok && S_ISDIR(st.st_mode);
        f.size   = ok && !f.is_dir ? st.st_size : 0;
        int k = g_count++;
        for (; k > 0 && before(&f, &g_file[k - 1]); k--) g_file[k] = g_file[k - 1];
        g_file[k] = f;
    }
    close(fd);
    return g_count;
}

int              files_count(void) { return g_count; }
const ex_file_t *files_at(int i)   { return &g_file[i]; }

int files_index(const char *name) {
    for (int i = 0; i < g_count; i++) if (!strcasecmp(g_file[i].name, name)) return i;
    return -1;
}

/* ── Kopyala / sil / taşı ───────────────────────────────────────────────── */

static int copy_file(const char *from, const char *to) {
    int in = open(from, O_RDONLY);
    if (in < 0) return -1;
    int out = open(to, O_CREAT | O_EXCL | O_WRONLY);     /* var olan dosyanın üzerine yazma */
    if (out < 0) { int e = errno; close(in); errno = e; return -1; }
    char *buf = malloc(16384);
    int r = buf ? 0 : -1, err = ENOMEM;
    for (int n; r == 0 && (n = read(in, buf, 16384)) != 0; ) {
        if (n < 0) { err = errno; r = -1; }
        else {
            int w = write(out, buf, n);
            if (w != n) { err = w < 0 ? errno : ENOSPC; r = -1; }
        }
    }
    free(buf);
    close(in);
    close(out);
    if (r < 0) { unlink(to); errno = err; }              /* yarım dosya bırakma */
    return r;
}

static int copy_tree(const char *from, const char *to, int depth) {
    struct stat st;
    if (stat(from, &st) < 0) return -1;
    if (S_ISREG(st.st_mode)) return copy_file(from, to);
    if (!S_ISDIR(st.st_mode)) { errno = EINVAL; return -1; }    /* aygıtın sonu yok */
    if (depth >= MAX_DEPTH) { errno = ENAMETOOLONG; return -1; }
    if (mkdir(to) < 0) return -1;
    int fd = open(from, O_RDONLY), r = 0;
    if (fd < 0) return -1;
    struct dirent *de;
    for (int i = 0; r == 0 && (de = readdir(fd, i)) != 0; i++) {
        if (is_dot(de->name)) continue;
        char a[ZX_PATH_MAX], b[ZX_PATH_MAX];
        if (path_join(from, de->name, a) < 0 || path_join(to, path_name(a), b) < 0) r = -1;
        else r = copy_tree(a, b, depth + 1);
    }
    close(fd);
    return r;
}

int files_copy(const char *from, const char *to) {
    if (path_inside(from, to)) { errno = EINVAL; return -1; }   /* klasör kendi içine kopyalanamaz */
    return copy_tree(from, to, 0);
}

static int remove_tree(const char *path, int depth) {
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    if (!S_ISDIR(st.st_mode)) return unlink(path);
    if (depth >= MAX_DEPTH) { errno = ENAMETOOLONG; return -1; }
    /* Silinen girdi sonrakilerin sırasını değiştirir: hep ilk gerçek girdi alınır */
    for (;;) {
        char child[ZX_PATH_MAX];
        int fd = open(path, O_RDONLY), found = 0;
        if (fd < 0) return -1;
        struct dirent *de;
        for (int i = 0; !found && (de = readdir(fd, i)) != 0; i++) {
            if (is_dot(de->name)) continue;
            found = path_join(path, de->name, child) == 0 ? 1 : -1;
        }
        close(fd);
        if (found < 0) return -1;
        if (!found) return rmdir(path);
        if (remove_tree(child, depth + 1) < 0) return -1;
    }
}

int files_remove(const char *path) { return remove_tree(path, 0); }

int files_move(const char *from, const char *to) {
    if (rename(from, to) == 0) return 0;
    if (errno != EXDEV) return -1;
    return files_copy(from, to) < 0 ? -1 : files_remove(from);
}

int files_free_name(const char *dir, const char *name, char *out) {
    struct stat st;
    if (path_join(dir, name, out) < 0) return -1;
    if (stat(out, &st) < 0) return 0;
    const char *dot = strrchr(name, '.');
    if (dot == name) dot = 0;                             /* ".ayar": uzantı değil, ad */
    int base = dot ? (int)(dot - name) : strlen(name);
    for (int i = 2; i < 100; i++) {
        char alt[EX_NAME_MAX + 8];
        memcpy(alt, name, base);
        snprintf(alt + base, sizeof(alt) - base, " (%d)%s", i, dot ? dot : "");
        if (strlen(alt) >= EX_NAME_MAX) { errno = ENAMETOOLONG; return -1; }
        if (path_join(dir, alt, out) < 0) return -1;
        if (stat(out, &st) < 0) return 0;
    }
    errno = EEXIST;
    return -1;
}
