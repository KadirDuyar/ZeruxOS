/* =============================================================================
 * ZeruX OS — Virtual File System (VFS) Core Abstraction
 * File: kernel/fs/vfs.c
 * =============================================================================
 *
 * Sanal Dosya Sistemi (VFS):
 *   - Tüm dosya sistemi ve cihaz sürücülerini (/dev, /proc, FAT32)
 *     ortak bir yol (path) ağacında birleştirir.
 *   - File Descriptor (FD) yönetimini ve yol çözümlemesini (Path Lookup) üstlenir.
 * =============================================================================
 */

#include "klog.h"
#include "vfs.h"
#include "epoll.h"
#include "kheap.h"
#include "serial.h"
#include "poll.h"
#include "task.h"
#include "events.h"
#include "filemap.h"
#include "timer.h"
#include "zerux/abi.h"
#include "cpu.h"
#include "security.h"
#include "filelock.h"
#include <stdbool.h>

#define MAX_MOUNTS 12

typedef struct {
    char        path[VFS_MAX_PATH_LEN];
    vfs_node_t *root_node;
} vfs_mount_t;

static vfs_mount_t g_mounts[MAX_MOUNTS];
static uint32_t    g_mount_count = 0;

/* Bütün sistemin açık dosyaları */
typedef struct {
    vfs_node_t *node;
    uint32_t    offset;
    uint32_t    flags;
    uint8_t     used;
    uint8_t     watched;                 /* bir epoll izliyor */
    uint32_t    refs;    /* dup / miras referans sayısı; 0 olunca node kapanır */
    char        owner[ZX_USER_MAX];      /* açan kullanıcı (sec_quota_take) */
    char       *path;                    /* vfs_fd_set_path */
} fd_entry_t;

static fd_entry_t g_fd_table[VFS_MAX_FDS];

/* Freestanding kstrlen / kstrcmp / kstrcpy helpers */
static size_t kstrlen(const char *str) {
    size_t len = 0;
    while (str && str[len]) len++;
    return len;
}

static int kstrncmp(const char *s1, const char *s2, size_t n) {
    while (n && *s1 && (*s1 == *s2)) {
        s1++; s2++; n--;
    }
    if (n == 0) return 0;
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

static char* kstrncpy(char *dest, const char *src, size_t n) {
    size_t i = 0;
    for (i = 0; i < n - 1 && src[i]; i++) {
        dest[i] = src[i];
    }
    dest[i] = '\0';
    return dest;
}

/* =============================================================================
 * vfs_init() — VFS Katmanını ve FD Tablosunu Sıfırlar
 * =============================================================================
 */
void vfs_init(void) {
    g_mount_count = 0;
    for (int i = 0; i < MAX_MOUNTS; i++) {
        g_mounts[i].path[0] = '\0';
        g_mounts[i].root_node = NULL;
    }
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        g_fd_table[i].node   = NULL;
        g_fd_table[i].offset = 0;
        g_fd_table[i].flags  = 0;
        g_fd_table[i].used   = 0;
        g_fd_table[i].refs   = 0;
    }

    kdbg("vfs", "Initialized VFS Layer & %d Process FD Slots.", VFS_MAX_FDS);
}

/* =============================================================================
 * vfs_register_mount() — Mount Noktası Kaydeder (örn. "/", "/dev", "/proc")
 * =============================================================================
 */
int vfs_register_mount(const char *path, vfs_node_t *root_node) {
    uint32_t fl = irq_save();                /* USB bellek çalışırken de takılabilir */
    if (!path || !root_node || g_mount_count >= MAX_MOUNTS) { irq_restore(fl); return -1; }

    kstrncpy(g_mounts[g_mount_count].path, path, VFS_MAX_PATH_LEN);
    g_mounts[g_mount_count].root_node = root_node;
    g_mount_count++;
    irq_restore(fl);
    kevent_mount(path, 1);

    kdbg("vfs", "Registered mount point '%s' -> Root Node '%s' (%p)",
                  path, root_node->name, root_node);
    return 0;
}

void vfs_unregister_mount(const vfs_node_t *root_node) {
    uint32_t fl = irq_save();
    for (uint32_t i = 0; i < g_mount_count; i++) {
        if (g_mounts[i].root_node != root_node) continue;
        kevent_mount(g_mounts[i].path, 0);
        for (g_mount_count--; i < g_mount_count; i++) g_mounts[i] = g_mounts[i + 1];
    }
    irq_restore(fl);
}

vfs_node_t* vfs_get_mount_info(uint32_t index, const char **out_path) {
    if (index >= g_mount_count) return NULL;
    if (out_path) *out_path = g_mounts[index].path;
    return g_mounts[index].root_node;
}

/* =============================================================================
 * vfs_lookup() — Path Çözümleme (örn. "/dev/serial0" -> serial0 vnode)
 * =============================================================================
 */
/* Diskten okunamayan klasör "dosya yok" gibi görünmesin: finddir nedeni göreve yazar */
void vfs_set_lookup_error(int err) {
    task_t *t = task_get_current();
    if (t) t->lookup_err = err;
}

int vfs_lookup_error(void) {
    task_t *t = task_get_current();
    return t && t->lookup_err ? t->lookup_err : -ZX_ENOENT;
}

/* Bağın hedefini yolun kalanının önüne koyar; ikisi de buf'tadır (2 * LINK_MAX). 0 | -errno */
#define LINK_MAX  1024
#define LINKS_MAX 40

static int follow_link(vfs_node_t *link, const char *rest, char *buf) {
    char *tail = buf + LINK_MAX;
    size_t n = kstrlen(rest) + 1;
    if (n > LINK_MAX) return -ZX_ENAMETOOLONG;
    for (size_t i = n; i-- > 0; ) tail[i] = rest[i];            /* rest buf'ın başında olabilir: sondan başa */
    int32_t len = link->ops->readlink(link, buf, LINK_MAX);
    if (len <= 0) return len < 0 ? len : -ZX_ENOENT;
    if ((size_t)len + 1 + n > LINK_MAX) return -ZX_ENAMETOOLONG;
    buf[len] = '/';
    for (size_t i = 0; i < n; i++) buf[len + 1 + i] = tail[i];
    return 0;
}

/* Bulunan yolun yazıldığı yer (vfs_real). Bağlama noktasının (root harf) üstüne çıkılmaz */
typedef struct { char *s; uint32_t n, root; } real_t;

static int real_add(real_t *p, const char *comp) {
    if (comp[0] == '.' && !comp[1]) return 0;
    if (comp[0] == '.' && comp[1] == '.' && !comp[2]) {
        while (p->n > p->root && p->s[--p->n] != '/') ;
        p->s[p->n] = '\0';
        return 0;
    }
    uint32_t len = (uint32_t)kstrlen(comp);
    if (p->n + 1 + len >= ZX_PATH_MAX) return -ZX_ENAMETOOLONG;
    p->s[p->n++] = '/';
    for (uint32_t i = 0; i < len; i++) p->s[p->n++] = comp[i];
    p->s[p->n] = '\0';
    return 0;
}

/* rest'in ilk adını comp'a alır. 0: bitti | 1 | -ENAMETOOLONG */
static int next_name(const char **rest, char comp[VFS_MAX_NAME_LEN]) {
    const char *p = *rest;
    int i = 0;
    while (*p == '/') p++;
    while (*p && *p != '/' && i < VFS_MAX_NAME_LEN - 1) comp[i++] = *p++;
    comp[i] = '\0';
    if (*p && *p != '/') return -ZX_ENAMETOOLONG;
    while (*p == '/') p++;
    *rest = p;
    return i > 0;
}

/* real: gezilen gerçek yol (bağsız); aranan yoksa kalan adlar olduğu gibi eklenir */
static uint32_t g_lookups = 1;

uint32_t vfs_node_stamp(void) { return g_lookups; }

static void mark_lookup(void) {
    task_t *t = task_get_current();
    if (!t || !t->is_user || t->lookup_mark) return;      /* çağrı bitince syscall.c ve linux.c siler */
    if (!++g_lookups) ++g_lookups;
    t->lookup_mark = g_lookups;
}

static vfs_node_t *walk(const char *path, int follow_last, char *real) {
    mark_lookup();
    vfs_set_lookup_error(-ZX_ENOENT);
    if (!path || path[0] != '/') return NULL;

    /* 1. En uzun eşleşen mount noktasını bul */
    vfs_node_t *curr = NULL;
    size_t best_len = 0;
    uint32_t fl = irq_save();                /* tablo tararken değişmesin */

    for (uint32_t i = 0; i < g_mount_count; i++) {
        size_t mlen = kstrlen(g_mounts[i].path);
        /* Bileşen sınırında eşleş: "/livex", "/live" mount'una düşmemeli */
        if (kstrncmp(path, g_mounts[i].path, mlen) == 0 &&
            (mlen == 1 || path[mlen] == '\0' || path[mlen] == '/')) {
            if (mlen > best_len) {
                best_len = mlen;
                curr = g_mounts[i].root_node;
            }
        }
    }

    irq_restore(fl);

    /* 2. Dizin yollarını tek tek finddir ile tara */
    vfs_node_t *root = curr;
    const char *rest = path + best_len;
    char comp[VFS_MAX_NAME_LEN], *buf = NULL;
    real_t out = { real, 0, 0 };
    if (real) {
        for (uint32_t i = 0; i < best_len; i++) real[out.n++] = path[i];
        if (best_len == 1) out.n = 0;
        real[out.n] = '\0';
        out.root = out.n;
    }
    int r = curr ? 0 : -ZX_ENOENT;
    for (int links = 0; r == 0 && (r = next_name(&rest, comp)) > 0; ) {
        vfs_node_t *dir = curr;
        uint32_t before = out.n;
        if (vfs_node_type(dir) != VFS_DIRECTORY) { r = -ZX_ENOTDIR; break; }      /* "dosya/ad": dosyanın içeriği dizin sanılmasın */
        curr = dir->ops && dir->ops->finddir ? dir->ops->finddir(dir, comp) : NULL;
        r = real ? real_add(&out, comp) : 0;
        if (!curr) { if (r == 0) r = vfs_lookup_error(); break; }
        if (r < 0 || vfs_node_type(curr) != VFS_SYMLINK || (!*rest && !follow_last)) continue;
        r = ++links > LINKS_MAX ? -ZX_ELOOP : buf || (buf = kmalloc(2 * LINK_MAX)) ? follow_link(curr, rest, buf) : -ZX_ENOMEM;
        if (r < 0) break;
        rest = buf;
        curr = buf[0] == '/' ? root : dir;
        if (real) { out.n = buf[0] == '/' ? out.root : before; real[out.n] = '\0'; }
    }
    if (r == -ZX_ENOENT && real && root) {
        int more;
        while ((more = next_name(&rest, comp)) > 0 && (more = real_add(&out, comp)) == 0) ;
        if (more < 0) r = more;
    }
    if (real && !out.n) { real[0] = '/'; real[1] = '\0'; }
    if (buf) kfree(buf);
    vfs_set_lookup_error(r < 0 ? r : 0);
    return r < 0 ? NULL : curr;
}

vfs_node_t *vfs_lookup(const char *path)      { return walk(path, 1, NULL); }
vfs_node_t *vfs_lookup_link(const char *path) { return walk(path, 0, NULL); }

int vfs_real(const char *path, int follow_last, char out[ZX_PATH_MAX]) {
    uint32_t i = 0;
    for (; path[i] && i < ZX_PATH_MAX - 1; i++) out[i] = path[i];          /* hiçbir şey bağlı değilse */
    out[i] = '\0';
    return walk(path, follow_last, out) ? 0 : vfs_lookup_error();
}

/* =============================================================================
 * vfs_open(), vfs_read(), vfs_write(), vfs_close() API'leri
 * =============================================================================
 */
static int32_t vfs_alloc_fd_nl(vfs_node_t *node, uint32_t flags) {
    if (!node) return -1;

    /* Boş FD Slotu bul */
    int fd = -1;
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        if (!g_fd_table[i].used) {
            fd = i;
            break;
        }
    }

    if (fd == -1) return -1;
    if (!sec_quota_take(g_fd_table[fd].owner, g_fd_table[0].owner, sizeof(fd_entry_t), VFS_MAX_FDS, SEC_USER_FILES, SEC_ALL_FILES)) return -1;

    g_fd_table[fd].node   = node;
    g_fd_table[fd].offset = 0;
    g_fd_table[fd].flags  = flags;
    g_fd_table[fd].used   = 1;
    g_fd_table[fd].refs   = 1;
    node->nonblock = (flags & ZX_O_NONBLOCK) != 0;

    return fd;
}

int32_t vfs_alloc_fd(vfs_node_t *node, uint32_t flags) {
    uint32_t fl = irq_save();
    int32_t r = vfs_alloc_fd_nl(node, flags);
    irq_restore(fl);
    return r;
}

int32_t vfs_open(const char *path, uint32_t flags) {
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return -1;

    uint32_t fl = irq_save();
    int fd = vfs_alloc_fd(node, flags);
    if (fd >= 0 && node->ops && node->ops->open) node->ops->open(node);
    irq_restore(fl);
    return fd < 0 ? -1 : fd;
}

vfs_node_t* vfs_get_node(int32_t fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return NULL;
    return g_fd_table[fd].node;
}

static int32_t read_node(vfs_node_t *node, uint32_t offset, uint32_t size, void *to) {
    return node->flags & VFS_KEEPS ? filemap_read(node, offset, size, to) : node->ops->read(node, offset, size, to);
}

int32_t vfs_read(int32_t fd, void *buffer, uint32_t size) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return -1;

    vfs_node_t *node = g_fd_table[fd].node;
    if (!node || !node->ops || !node->ops->read) return -1;

    int32_t bytes_read = read_node(node, g_fd_table[fd].offset, size, buffer);
    if (bytes_read > 0) {
        g_fd_table[fd].offset += bytes_read;
    }
    return bytes_read;
}

int32_t vfs_pread(int32_t fd, void *buffer, uint32_t size, uint32_t offset) {
    vfs_node_t *node = vfs_get_node(fd);
    return node && node->ops && node->ops->read ? read_node(node, offset, size, buffer) : -1;
}

int32_t vfs_write(int32_t fd, const void *buffer, uint32_t size) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return -1;

    vfs_node_t *node = g_fd_table[fd].node;
    if (!node || !node->ops || !node->ops->write) return -1;

    int32_t bytes_written = node->ops->write(node, g_fd_table[fd].offset, size, (const uint8_t*)buffer);
    if (bytes_written > 0) {
        if (node->map) filemap_written(node, g_fd_table[fd].offset, buffer, (uint32_t)bytes_written);
        g_fd_table[fd].offset += bytes_written;
    }
    return bytes_written;
}

int32_t vfs_pwrite(int32_t fd, const void *buffer, uint32_t size, uint32_t offset) {
    vfs_node_t *node = vfs_get_node(fd);
    int32_t r = node && node->ops && node->ops->write ? node->ops->write(node, offset, size, (const uint8_t *)buffer) : -1;
    if (r > 0 && node->map) filemap_written(node, offset, buffer, (uint32_t)r);
    return r;
}

static int32_t vfs_close_nl(int32_t fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return -1;

    /* Başka bir task fd'si (dup/miras) hâlâ bu açık dosyayı kullanıyorsa
     * yalnızca referansı düşür. */
    if (g_fd_table[fd].refs > 1) {
        g_fd_table[fd].refs--;
        return 0;
    }

    if (g_fd_table[fd].watched) epoll_forget(fd);
    vfs_node_t *node = g_fd_table[fd].node;
    filelock_drop(node, FILELOCK_OPEN(fd));
    if (node && node->ops && node->ops->close) {
        node->ops->close(node);
    }

    g_fd_table[fd].node   = NULL;
    g_fd_table[fd].offset = 0;
    g_fd_table[fd].used   = 0;
    g_fd_table[fd].watched = 0;
    g_fd_table[fd].refs   = 0;
    g_fd_table[fd].owner[0] = '\0';
    kfree(g_fd_table[fd].path);
    g_fd_table[fd].path = NULL;
    return 0;
}

int vfs_fd_set_path(int32_t fd, const char *path) {
    uint32_t n = (uint32_t)kstrlen(path) + 1;
    char *p = kmalloc(n);
    if (!p) return -ZX_ENOMEM;
    kstrncpy(p, path, n);
    uint32_t fl = irq_save();
    char *old = p;
    if (vfs_get_node(fd)) { old = g_fd_table[fd].path; g_fd_table[fd].path = p; }
    irq_restore(fl);
    kfree(old);
    return 0;
}

const char *vfs_fd_path(int32_t fd) { return vfs_get_node(fd) ? g_fd_table[fd].path : NULL; }

int vfs_fsync(int32_t fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return -ZX_EBADF;
    vfs_node_t *node = g_fd_table[fd].node;
    return node && node->ops && node->ops->sync ? node->ops->sync(node) : 0;
}

/* Kapatırken: başka kopyası açıksa diske yazmayı o üstlenir */
int vfs_sync(int32_t fd) {
    return fd >= 0 && fd < VFS_MAX_FDS && g_fd_table[fd].used && g_fd_table[fd].refs > 1 ? 0 : vfs_fsync(fd);
}

int32_t vfs_close(int32_t fd) {
    uint32_t fl = irq_save();
    int32_t r = vfs_close_nl(fd);
    irq_restore(fl);
    return r;
}

/* =============================================================================
 * Aşama 1 — POSIX yardımcıları
 * =============================================================================
 */
static int32_t vfs_fd_ref_nl(int32_t fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return -ZX_EBADF;
    g_fd_table[fd].refs++;
    return fd;
}

int32_t vfs_fd_ref(int32_t fd) {
    uint32_t fl = irq_save();
    int32_t r = vfs_fd_ref_nl(fd);
    irq_restore(fl);
    return r;
}

uint32_t vfs_fd_refs(int32_t fd) { return vfs_get_node(fd) ? g_fd_table[fd].refs : 0; }

void vfs_watch(int32_t fd) { if (vfs_get_node(fd)) g_fd_table[fd].watched = 1; }

uint32_t vfs_fd_flags(int32_t fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return 0;
    return g_fd_table[fd].flags;
}

void vfs_fd_set_flags(int32_t fd, uint32_t flags) {
    const uint32_t can = ZX_O_NONBLOCK | ZX_O_APPEND;
    uint32_t fl = irq_save();
    vfs_node_t *node = vfs_get_node(fd);
    if (node) {
        g_fd_table[fd].flags = (g_fd_table[fd].flags & ~can) | (flags & can);
        node->nonblock = (flags & ZX_O_NONBLOCK) != 0;
    }
    irq_restore(fl);
}

uint32_t vfs_node_type(const vfs_node_t *node) {
    if (!node) return 0;
    /* flags alanının alt 3 biti tip değeridir (VFS_FILE=1 .. VFS_SYMLINK=6);
     * bit maskesi DEĞİL — VFS_CHARDEVICE (3) & VFS_DIRECTORY (2) != 0 olur. */
    return node->flags & 0x07u;
}

int32_t vfs_lseek(int32_t fd, int32_t offset, int whence) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return -ZX_EBADF;
    vfs_node_t *node = g_fd_table[fd].node;
    uint32_t type = vfs_node_type(node);
    if (type != VFS_FILE && type != VFS_BLOCKDEVICE && type != VFS_DIRECTORY) return -ZX_ESPIPE;       /* klasörde: kaçıncı girdi */

    int64_t base;
    switch (whence) {
        case ZX_SEEK_SET: base = 0; break;
        case ZX_SEEK_CUR: base = (int64_t)g_fd_table[fd].offset; break;
        case ZX_SEEK_END: base = (int64_t)node->length; break;
        default: return -ZX_EINVAL;
    }
    int64_t pos = base + (int64_t)offset;
    if (pos < 0 || pos > 0x7FFFFFFF) return -ZX_EINVAL;
    g_fd_table[fd].offset = (uint32_t)pos;
    return (int32_t)pos;
}

int vfs_truncate(int32_t fd, uint32_t size) {
    vfs_node_t *node = vfs_get_node(fd);
    if (!node) return -ZX_EBADF;
    if (vfs_node_type(node) != VFS_FILE || !node->ops || !node->ops->truncate) return size ? -ZX_EINVAL : 0;   /* /live, /wire: anlamsız */
    int r = node->ops->truncate(node, size);
    if (r == 0 && node->map) filemap_resized(node, size);
    return r;
}

int32_t vfs_seek_end(int32_t fd) {
    return vfs_lseek(fd, 0, ZX_SEEK_END);
}

int vfs_path_normalize(const char *cwd, const char *in, char *out, uint32_t out_sz) {
    if (!in || !out || out_sz < 2) return -ZX_EINVAL;
    if (in[0] == '\0') return -ZX_ENOENT;

    /* Birleştirilmiş ham yol: mutlak ise in, değilse cwd + "/" + in */
    char raw[ZX_PATH_MAX * 2];
    uint32_t n = 0;
    if (in[0] != '/') {
        const char *c = (cwd && cwd[0] == '/') ? cwd : "/";
        while (*c && n < sizeof(raw) - 1) raw[n++] = *c++;
        if (n < sizeof(raw) - 1) raw[n++] = '/';
    }
    for (const char *p = in; *p; p++) {
        if (n >= sizeof(raw) - 1) return -ZX_ENAMETOOLONG;
        raw[n++] = *p;
    }
    raw[n] = '\0';

    /* Bileşen bileşen işle: "", "." atlanır, ".." bir üst bileşeni siler */
    uint32_t o = 0;
    out[o++] = '/';
    uint32_t i = 0;
    while (raw[i]) {
        while (raw[i] == '/') i++;
        if (!raw[i]) break;
        uint32_t start = i;
        while (raw[i] && raw[i] != '/') i++;
        uint32_t len = i - start;

        if (len == 1 && raw[start] == '.') continue;
        if (len == 2 && raw[start] == '.' && raw[start + 1] == '.') {
            if (o > 1) {
                o--;                                  /* sondaki '/' veya karakter */
                while (o > 1 && out[o - 1] != '/') o--;
                if (o > 1) o--;                       /* ayırıcı '/' */
                if (o == 0) o = 1;
            }
            continue;
        }
        if (len >= ZX_NAME_MAX) return -ZX_ENAMETOOLONG;
        if (o > 1) {
            if (o >= out_sz - 1) return -ZX_ENAMETOOLONG;
            out[o++] = '/';
        }
        if (o + len >= out_sz) return -ZX_ENAMETOOLONG;
        for (uint32_t k = 0; k < len; k++) out[o++] = raw[start + k];
    }
    out[o] = '\0';
    return 0;
}

/* "/a/b/c" -> parent "/a/b", name "c". Kök için -EINVAL. */
static int vfs_split_parent(const char *abs, char *parent, uint32_t psz, char *name, uint32_t nsz) {
    uint32_t len = (uint32_t)kstrlen(abs);
    if (len < 2 || abs[0] != '/') return -ZX_EINVAL;
    uint32_t slash = len;
    while (slash > 0 && abs[slash - 1] != '/') slash--;
    /* slash = son bileşenin başlangıcı */
    uint32_t nlen = len - slash;
    if (nlen == 0 || nlen >= nsz) return -ZX_ENAMETOOLONG;
    for (uint32_t i = 0; i < nlen; i++) name[i] = abs[slash + i];
    name[nlen] = '\0';

    uint32_t plen = (slash > 1) ? slash - 1 : 1;   /* "/x" -> "/" */
    if (plen >= psz) return -ZX_ENAMETOOLONG;
    for (uint32_t i = 0; i < plen; i++) parent[i] = abs[i];
    parent[plen] = '\0';
    return 0;
}

/* abs_path'in klasörü ve son adı: 0 | -errno */
static int parent_of(const char *abs_path, vfs_node_t **dir, char name[ZX_NAME_MAX]) {
    char parent[ZX_PATH_MAX];
    int r = vfs_split_parent(abs_path, parent, sizeof(parent), name, ZX_NAME_MAX);
    if (r < 0) return r;
    if (!(*dir = vfs_lookup(parent))) return vfs_lookup_error();
    return vfs_node_type(*dir) != VFS_DIRECTORY ? -ZX_ENOTDIR : (*dir)->ops ? 0 : -ZX_EROFS;
}

typedef int (*vfs_dirop_t)(struct vfs_node *dir, const char *name);

static int vfs_dir_op(const char *abs_path, int which) {
    char name[ZX_NAME_MAX];
    vfs_node_t *dir;
    int r = parent_of(abs_path, &dir, name);
    if (r < 0) return r;

    vfs_dirop_t op = NULL;
    switch (which) {
        case 0: op = dir->ops->create; break;
        case 1: op = dir->ops->mkdir;  break;
        case 2: op = dir->ops->unlink; break;
        case 3: op = dir->ops->rmdir;  break;
        default: return -ZX_EINVAL;
    }
    if (!op) return -ZX_EROFS;
    /* Silinen dosya önbellek yüzünden diskte kalmasın; silinirken okunmuş olabilir: sonra da bakılır */
    vfs_node_t *node = which == 2 ? vfs_lookup_link(abs_path) : NULL;
    if (node) filemap_forget(node);
    r = op(dir, name);
    if (node && r == 0) filemap_forget(node);
    return r;
}

int vfs_create(const char *abs_path) { return vfs_dir_op(abs_path, 0); }
int vfs_mkdir(const char *abs_path)  { return vfs_dir_op(abs_path, 1); }
int vfs_unlink(const char *abs_path) { return vfs_dir_op(abs_path, 2); }
int vfs_rmdir(const char *abs_path)  { return vfs_dir_op(abs_path, 3); }

int vfs_rename(const char *abs_old, const char *abs_new) {
    char oparent[ZX_PATH_MAX], nparent[ZX_PATH_MAX], oname[ZX_NAME_MAX], nname[ZX_NAME_MAX];
    int r = vfs_split_parent(abs_old, oparent, sizeof(oparent), oname, sizeof(oname));
    if (r == 0) r = vfs_split_parent(abs_new, nparent, sizeof(nparent), nname, sizeof(nname));
    if (r < 0) return r;

    vfs_node_t *od = vfs_lookup(oparent), *nd = od ? vfs_lookup(nparent) : NULL;
    if (!od || !nd) return vfs_lookup_error();
    if (vfs_node_type(od) != VFS_DIRECTORY || vfs_node_type(nd) != VFS_DIRECTORY) return -ZX_ENOTDIR;
    if (!od->ops || !od->ops->rename) return -ZX_EROFS;
    if (!nd->ops || nd->ops->rename != od->ops->rename) return -ZX_EXDEV;
    vfs_node_t *over = vfs_lookup_link(abs_new);
    if (over) filemap_forget(over);
    return od->ops->rename(od, oname, nd, nname);
}

int vfs_symlink(const char *target, const char *abs_path) {
    char name[ZX_NAME_MAX];
    vfs_node_t *dir;
    int r = parent_of(abs_path, &dir, name);
    return r < 0 ? r : dir->ops->symlink ? dir->ops->symlink(dir, name, target) : -ZX_EPERM;
}

int vfs_link(const char *abs_old, const char *abs_new) {
    char name[ZX_NAME_MAX];
    vfs_node_t *dir, *node;
    int r = parent_of(abs_new, &dir, name);
    if (r < 0) return r;
    if (!(node = vfs_lookup_link(abs_old))) return vfs_lookup_error();
    if (!dir->ops->link) return -ZX_EPERM;
    return node->ops && node->ops->getattr == dir->ops->getattr ? dir->ops->link(dir, name, node) : -ZX_EXDEV;
}

struct dirent* vfs_readdir(int32_t fd, uint32_t index) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_fd_table[fd].used) return NULL;

    vfs_node_t *node = g_fd_table[fd].node;
    if (!node || !node->ops || !node->ops->readdir) return NULL;

    return node->ops->readdir(node, index);
}
