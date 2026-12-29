/* =============================================================================
 * ZeruX OS — Dosya işlemleri (listele, kopyala, taşı, sil, aç, pano)
 * File: user_apps/libc/files.c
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

static int compare(const ex_file_t *a, const ex_file_t *b, int key) {
    if (key == FILES_BY_SIZE && a->size != b->size) return a->size < b->size ? -1 : 1;
    if (key == FILES_BY_TYPE && !a->is_dir) {
        const char *x = strrchr(a->name, '.'), *y = strrchr(b->name, '.');
        int r = strcasecmp(x ? x : "", y ? y : "");
        if (r) return r;
    }
    return strcasecmp(a->name, b->name);
}

void files_sort(int key, int descending) {
    for (int i = 1; i < g_count; i++) {
        ex_file_t f = g_file[i];
        int k = i;
        for (; k > 0; k--) {
            const ex_file_t *p = &g_file[k - 1];
            int r = compare(&f, p, key);
            if (f.is_dir != p->is_dir ? p->is_dir : (descending ? -r : r) >= 0) break;
            g_file[k] = *p;
        }
        g_file[k] = f;
    }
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
    if (close(out) < 0 && r == 0) { err = errno; r = -1; }       /* son yazma diske inemedi */
    if (r < 0) { unlink(to); errno = err; }              /* yarım dosya bırakma */
    return r;
}

void path_home(const char *sub, char *out) {
    const char *home = getenv("HOME");
    char base[ZX_PATH_MAX];
    if (!home || home[0] != '/' || strlen(home) >= ZX_PATH_MAX) home = "/disk/fat0/users/system";
    strcpy(base, home);
    if (!sub[0] || path_join(base, sub, out) < 0) strcpy(out, base);
}

int files_create(const char *path) {
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY);
    if (fd < 0) return -1;
    close(fd);
    return 0;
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

/* ── Açma ───────────────────────────────────────────────────────────────── */

static const char EDITOR[] = FILES_APP_DIR "editor.elf";

int files_is_image(const char *name) {
    return path_has_ext(name, "png") || path_has_ext(name, "jpg") || path_has_ext(name, "jpeg") || path_has_ext(name, "bmp");
}

int files_is_audio(const char *name) { return path_has_ext(name, "mp3") || path_has_ext(name, "wav"); }

int files_is_video(const char *name) {
    static const char *const EXT[] = { "avi", "mp4", "mkv", "webm", "mov" };
    for (unsigned i = 0; i < sizeof(EXT) / sizeof(EXT[0]); i++) if (path_has_ext(name, EXT[i])) return 1;
    return 0;
}

const char *files_app(const char *name) {
    if (path_has_ext(name, "html") || path_has_ext(name, "htm")) return FILES_APP_DIR "aurora.elf";
    if (files_is_image(name)) return FILES_APP_DIR "viewer.elf";
    if (files_is_audio(name)) return FILES_APP_DIR "music.elf";
    if (files_is_video(name)) return FILES_APP_DIR "video.elf";
    static const char *const TEXT[] = { "txt", "md", "log", "cfg", "ini", "csv", "json", "css", "js", "c", "h", "asm", "s", "py", "rs", "sh" };
    for (unsigned i = 0; i < sizeof(TEXT) / sizeof(TEXT[0]); i++) if (path_has_ext(name, TEXT[i])) return EDITOR;
    return 0;
}

int files_edit(const char *path) {
    const char *av[] = { EDITOR, path, 0 };
    return spawn(EDITOR, av);
}

int files_open(const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    const char *app = S_ISDIR(st.st_mode) ? 0 : files_app(path);
    if (!app && !S_ISDIR(st.st_mode) && path_has_ext(path, "elf")) {
        const char *self[] = { path, 0 };
        return spawn(path, self);
    }
    if (!app) app = FILES_APP_DIR "explorer.elf";
    const char *av[] = { app, path, 0 };
    return spawn(app, av);
}

/* ── Pano ───────────────────────────────────────────────────────────────── */

/* Gezginin veri klasöründe: her kullanıcının panosu ayrıdır */
static const char *clip_file(int make) {
    static char path[ZX_PATH_MAX];
    char user[ZX_USER_MAX];
    if (sec_user(user, sizeof(user)) < 0 || !strcmp(user, "system")) strcpy(path, "/disk/fat0/data/explorer");
    else snprintf(path, sizeof(path), "/disk/fat0/users/%s/data/explorer", user);
    if (make) mkdir(path);
    strcat(path, "/pano.txt");
    return path;
}

static char g_clip[FILES_CLIP_MAX];

int files_clip_set(int cut, const char *paths) {
    int n = strlen(paths);
    if (n + 6 > FILES_CLIP_MAX) { errno = ENOSPC; return -1; }
    int fd = creat(clip_file(1));
    if (fd < 0) return -1;
    int ok = write(fd, cut ? "cut\n" : "copy\n", cut ? 4 : 5) > 0 && write(fd, paths, n) == n;
    close(fd);
    return ok ? 0 : -1;
}

int files_clip_get(int *cut, char *paths, int cap) {
    int fd = open(clip_file(0), O_RDONLY), n = 0, r, count = 0;
    paths[0] = '\0';
    if (fd < 0) return 0;
    while (n < cap - 1 && (r = read(fd, paths + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    paths[n] = '\0';
    *cut = !strncmp(paths, "cut\n", 4);
    char *body = strchr(paths, '\n');
    if (!body || (!*cut && strncmp(paths, "copy\n", 5))) { paths[0] = '\0'; return 0; }
    memmove(paths, body + 1, strlen(body + 1) + 1);
    for (char *p = paths; *p; p++) if (*p == '\n') count++;
    return count;
}

int files_paste(const char *dir, char *last) {
    int cut, done = 0;
    if (!files_clip_get(&cut, g_clip, sizeof(g_clip))) return 0;
    for (char *p = g_clip, *nl; (nl = strchr(p, '\n')) != 0; p = nl + 1) {
        char from_dir[ZX_PATH_MAX];
        *nl = '\0';
        if (*p != '/' || nl - p >= ZX_PATH_MAX) continue;
        path_parent(p, from_dir);
        if (cut && !strcasecmp(from_dir, dir)) continue;         /* aynı yere taşımak bir şey değiştirmez */
        int r = files_free_name(dir, path_name(p), last);
        if (r == 0) r = cut ? files_move(p, last) : files_copy(p, last);
        if (r < 0) return -1;
        done++;
    }
    if (cut) unlink(clip_file(0));                                   /* taşınan dosya ikinci kez taşınamaz */
    return done;
}
