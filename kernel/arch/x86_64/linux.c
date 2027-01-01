/* =============================================================================
 * ZeruX OS — Linux programlarının sistem çağrıları (x86_64)
 * File: kernel/arch/x86_64/linux.c
 * =============================================================================
 * ZeruX, Linux değildir: bu dosya yalnızca hazır Linux programları (hedef: Firefox)
 * çalışsın diye onların çağrılarını ZeruX'un kendi çağrılarına çevirir. Numaralar ve
 * yapılar Linux'un x86_64 ABI'sindendir.
 *
 *  - Giriş ayrıdır: program `syscall` komutunu kullanır; int 0x80 ona, bu kapı da ZeruX
 *    programlarına kapalıdır.
 *  - Hiçbir ZX_CAP_* yetkisi yoktur; dosya olarak yalnızca LINUX_ROOT'un altını görür.
 *  - Olmayan çağrı -ENOSYS alır ve loga bir kez yazılır. Başarı uydurulmaz: C kütüphanesi
 *    eksik çağrıda eski yola geçebilir, yanlış sonuçta geçemez.
 * =============================================================================
 */
#include "linux_abi.h"
#include "cpu.h"
#include "events.h"
#include "ext2.h"
#include "filelock.h"
#include "klog.h"
#include "linuxfs.h"
#include "pcm.h"
#include "pmm.h"
#include "random.h"
#include "rtc.h"
#include "security.h"
#include "shm.h"
#include "smp.h"
#include "syscall.h"
#include "task.h"
#include "timer.h"
#include "unix.h"
#include "vfs.h"
#include "zerux/abi.h"

#define ENOTTY      25
#define AT_FDCWD    (-100)
#define AT_EMPTY    0x1000
#define PATH_MAX    ZX_PATH_MAX
#define NS          1000000000ull

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static task_t *self(void) { return task_get_current(); }

#define put linux_put
#define get linux_get

/* ── Yollar ─────────────────────────────────────────────────────────────── */

/* ZeruX yolunun Linux programına görünen hâli; LINUX_ROOT dışındaysa NULL */
static const char *visible(const char *path) {
    uint32_t n = sizeof(LINUX_ROOT) - 1;
    for (uint32_t i = 0; i < n; i++) if (path[i] != LINUX_ROOT[i]) return NULL;
    return path[n] == '/' ? path + n : path[n] ? NULL : "/";
}

static const char *cwd(void) {
    const char *v = visible(self()->proc->cwd);
    return v ? v : "/";                          /* ZeruX klasöründen başlatıldı */
}

const char *linux_cwd(void) { return cwd(); }

/* Göreli yolun başladığı klasör: 0 | -errno */
static int folder(int32_t dir, const char **from) {
    *from = cwd();
    if (dir == AT_FDCWD) return 0;
    int32_t kfd = dir < 0 ? TASK_FD_FREE : proc_fd(self()->proc, (uintptr_t)dir);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    const char *path = kfd < 0 ? NULL : vfs_fd_path(kfd);
    if (path) *from = visible(path);
    return path && *from ? 0 : -ZX_ENOTDIR;
}

static void rooted(const char *path, char out[PATH_MAX]) {
    uint32_t n = sizeof(LINUX_ROOT) - 1;
    for (uint32_t i = 0; i < n; i++) out[i] = LINUX_ROOT[i];
    for (uint32_t i = 0; n < PATH_MAX - 1 && path[i]; i++) out[n++] = path[i];
    out[n] = '\0';
}

/* /proc ve /dev diskte değildir. Yol oradaysa oradaki adı, değilse NULL */
static const char *special(const char *path) {
    const char *v = visible(path);
    return v && linuxfs_owns(v) ? v : NULL;
}

/* Programın verdiği yol -> ZeruX yolu. ".." önce çözülür: kökün üstüne çıkılamaz. Diskteki bağlar
 * burada çözülür (last: sonuncusu da): izin denetimi dosyanın gerçek yerine bakar. 0 | -errno */
static int resolve(int32_t dir, uintptr_t upath, int last, char out[PATH_MAX]) {
    char path[PATH_MAX], full[PATH_MAX];
    uint8_t first;
    int r = get(&first, upath, 1);
    if (r < 0) return r;
    if (!first) return -ZX_ENOENT;
    const char *from = "/";
    if (first != '/' && (r = folder(dir, &from)) < 0) return r;
    r = syscall_user_path(upath, from, path);
    if (r < 0) return r;
    if (kstrlen(path) + sizeof(LINUX_ROOT) > PATH_MAX) return -ZX_ENAMETOOLONG;
    rooted(path, full);
    if (special(full)) { rooted(path, out); return 0; }
    r = vfs_real(full, last, out);
    return r == -ZX_ENOENT ? 0 : r;              /* olmayan dosyayı işin kendisi söyler */
}

/* execve ve readlink: programın kendi dosyası (LINUX_ROOT'un dışında da olabilir) */
static int is_self(const char *path) { return same(path, LINUX_ROOT "/proc/self/exe"); }

/* Linux açılış bayrakları -> ZX_O_* */
static uint32_t open_flags(uint32_t f) {
    return (f & 3) | (f & 0x40 ? ZX_O_CREAT : 0) | (f & 0x80 ? ZX_O_EXCL : 0) | (f & 0x200 ? ZX_O_TRUNC : 0) |
           (f & 0x400 ? ZX_O_APPEND : 0) | (f & 0x800 ? ZX_O_NONBLOCK : 0) | (f & 0x80000 ? ZX_O_CLOEXEC : 0);
}

/* 1970'ten beri ns; geri gitmez. Saniyenin kesri işlemci sayacından gelir. Kesmeler uzun süre kapalı kalınca timer_get_ns()
 * geri kalır: saniyede bir saat yongasına bakılır, ilerideyse ona geçilir (dosya zamanları da yongadandır) */
static uint64_t unix_ns(void) {
    static uint64_t s_base, s_checked;
    uint64_t up = timer_get_ns();
    if (!s_base || up - s_checked >= NS) {
        uint64_t chip = (uint64_t)rtc_unix_time() * NS;
        up = s_checked = timer_get_ns();
        if (chip > s_base + up) s_base = chip - up;
    }
    return s_base + up;
}

/* ── İzinler ────────────────────────────────────────────────────────────── */

/* Program uid 1000'dir; dosyanın izin alanlarına Linux gibi uyulur. want: 4 oku, 2 yaz, 1 çalıştır.
 * Asıl sınır bu değil, sec_check_path'tir: program yalnızca /linux'u görür, onun da yazılabilir klasörlerine yazar */
static int mode_allows(vfs_node_t *node, uint32_t want) {
    vfs_attr_t a;
    if (!want || !node || !node->ops || !node->ops->getattr) return 0;
    int r = node->ops->getattr(node, &a);
    if (r < 0) return r;
    uint32_t has = a.uid == LINUX_UID ? a.mode >> 6 : a.gid == LINUX_UID ? a.mode >> 3 : a.mode;
    return (has & want) == want ? 0 : -ZX_EACCES;
}

/* path'in klasörüne ad eklenip silinebilir mi */
static int parent_allows(const char *path) {
    char dir[PATH_MAX];
    uint32_t n = 0;
    for (uint32_t i = 0; path[i] && i < PATH_MAX - 1; i++) { dir[i] = path[i]; if (path[i] == '/') n = i; }
    dir[n ? n : 1] = '\0';
    return mode_allows(vfs_lookup(dir), 3);
}

/* Yeni açılan dosya ya da klasör programındır */
static void own_new(const char *path, uint32_t mode) {
    vfs_node_t *node = vfs_lookup_link(path);
    vfs_attr_t a = { .mode = mode & 07777u & ~(uint32_t)self()->proc->linux_umask, .uid = LINUX_UID, .gid = LINUX_UID };
    if (node && node->ops && node->ops->setattr) node->ops->setattr(node, &a, VFS_SET_MODE | VFS_SET_UID | VFS_SET_GID);
}

/* path NULL: yeri bilinmeyen açık dosya */
static int set_attr(vfs_node_t *node, const char *path, const vfs_attr_t *to, uint32_t what) {
    vfs_attr_t a;
    if (!path || !node || !node->ops || !node->ops->setattr || !node->ops->getattr) return -ZX_EPERM;
    int r = sec_check_path(path, 1);
    if (r == 0) r = node->ops->getattr(node, &a);
    if (r < 0) return r;
    return a.uid != LINUX_UID ? -ZX_EPERM : what ? node->ops->setattr(node, to, what) : 0;
}

/* /proc ve /dev'deki bağları izler; path hedefle değişir. Hedefi yol olmayan açık dosya: numarası | -1: yol çözüldü | -errno - 1 */
static int follow(char path[PATH_MAX]) {
    for (int i = 0; i < 8; i++) {
        const char *v = special(path);
        if (!v) return -1;
        int n = linuxfs_fd(v);
        if (n >= 0) return n;
        char to[PATH_MAX];
        n = linuxfs_readlink(v, to);
        if (n < 0 && n != -ZX_EINVAL && n != -ZX_ENOENT) return n - 1;      /* ENOENT: /dev/shm'de yeni dosya olabilir, açan karar verir */
        if (n <= 0 || to[0] != '/') return -1;
        rooted(to, path);
    }
    return -ZX_ELOOP - 1;
}

static intptr_t open_at(int32_t dir, uintptr_t upath, uint32_t flags, uint32_t mode) {
    char path[PATH_MAX];
    if (flags & 0x400000) return -ZX_EOPNOTSUPP;                  /* O_TMPFILE: program adlı geçici dosyayla dener */
    int fresh = 0, r = resolve(dir, upath, !(flags & 0x20000) && (flags & 0xC0) != 0xC0, path);      /* O_NOFOLLOW; O_CREAT | O_EXCL */
    if (r < 0) return r;
    if ((r = follow(path)) >= 0) {
        intptr_t fd = syscall_native(ZX_SYS_DUP, (uintptr_t)r, 0, 0);
        if (fd >= 0 && (flags & LINUX_CLOEXEC)) proc_set_cloexec(self()->proc, (uint32_t)fd, 1);
        return fd;
    }
    if (r < -1) return r + 1;
    const char *v = special(path);
    if (!v) {
        vfs_node_t *node = vfs_lookup_link(path);
        uint32_t how = flags & 3;
        fresh = !node && vfs_lookup_error() == -ZX_ENOENT && (flags & 0x40);
        if (node && vfs_node_type(node) == VFS_SYMLINK && !(flags & 0x40)) return -ZX_ELOOP;
        if (node && (flags & 0x10000) && vfs_node_type(node) != VFS_DIRECTORY) return -ZX_ENOTDIR;      /* O_DIRECTORY */
        r = fresh ? parent_allows(path) : mode_allows(node, (how != 1 ? 4u : 0) | (how || (flags & 0x200) ? 2u : 0));
        if (r < 0) return r;
    }
    int32_t kfd = v ? linuxfs_open(v, open_flags(flags)) : -1;
    if (v && kfd < 0) return kfd;
    intptr_t fd = v ? syscall_fd_give(kfd, open_flags(flags)) : syscall_open(path, open_flags(flags));
    if (fd < 0) return fd;
    if (fresh) own_new(path, mode);
    kfd = proc_fd(self()->proc, (uintptr_t)fd);
    if (kfd >= 0) {
        if ((flags & 0x10000) && vfs_node_type(vfs_get_node(kfd)) != VFS_DIRECTORY) { syscall_native(SYS_CLOSE, (uintptr_t)fd, 0, 0); return -ZX_ENOTDIR; }
        vfs_fd_set_path(kfd, path);              /* yer yoksa: klasöre göre yol ENOTDIR alır, /proc/self/fd adı göstermez */
    }
    return fd;
}

static intptr_t path_op(int32_t dir, uintptr_t upath, int which, uint32_t mode) {
    char path[PATH_MAX];
    int r = resolve(dir, upath, 0, path);
    if (r < 0) return r;
    const char *v = special(path);
    if (v) return which == 1 ? linuxfs_unlink(v) : -ZX_EPERM;
    if (which == 1 && sec_check_path(path, 1) == 0 && (r = unix_unlink(visible(path))) != -ZX_ENOENT) return r;      /* yerel soketin adı */
    if (which == 0 && vfs_lookup_link(path)) return -ZX_EEXIST;
    if ((r = parent_allows(path)) == 0) r = syscall_path_op(path, which);
    if (r == 0 && which == 0) own_new(path, mode);
    return r;
}

static intptr_t rename_at(int32_t dir, uintptr_t ufrom, int32_t dir2, uintptr_t uto, uintptr_t flags) {
    char from[PATH_MAX], to[PATH_MAX];
    if (flags) return -ZX_EINVAL;                /* NOREPLACE, EXCHANGE: yok */
    int r = resolve(dir, ufrom, 0, from);
    if (r == 0) r = resolve(dir2, uto, 0, to);
    if (r < 0) return r;
    if (special(from) || special(to)) return -ZX_EXDEV;
    if ((r = parent_allows(from)) == 0) r = parent_allows(to);
    return r < 0 ? r : syscall_rename(from, to);
}

static intptr_t symlink_at(uintptr_t utarget, int32_t dir, uintptr_t upath) {
    char path[PATH_MAX], target[PATH_MAX];
    uint32_t n = 0;
    do {
        if (n == PATH_MAX) return -ZX_ENAMETOOLONG;
        if (get(&target[n], utarget + n, 1) < 0) return -ZX_EFAULT;
    } while (target[n++]);
    int r = resolve(dir, upath, 0, path);
    if (r == 0) r = special(path) ? -ZX_EPERM : sec_check_path(path, 1);
    if (r == 0) r = parent_allows(path);
    if (r == 0 && (r = vfs_symlink(target, path)) == 0) own_new(path, 0777);
    return r;
}

static intptr_t link_at(int32_t dir, uintptr_t ufrom, int32_t dir2, uintptr_t uto, uint32_t flags) {
    char from[PATH_MAX], to[PATH_MAX];
    if (flags & ~0x400u) return -ZX_EINVAL;      /* AT_SYMLINK_FOLLOW */
    int r = resolve(dir, ufrom, (flags & 0x400) != 0, from);
    if (r == 0) r = resolve(dir2, uto, 0, to);
    if (r == 0 && (special(from) || special(to))) r = -ZX_EXDEV;
    if (r == 0) r = sec_check_path(from, 1);     /* ikinci ad, yazılamayan dosyayı yazılabilir klasöre taşımasın */
    if (r == 0) r = sec_check_path(to, 1);
    if (r == 0) r = parent_allows(to);
    return r < 0 ? r : vfs_link(from, to);
}

static intptr_t change_dir(uintptr_t upath) {
    char path[PATH_MAX];
    int r = resolve(AT_FDCWD, upath, 1, path);
    if (r == 0) r = mode_allows(vfs_lookup(path), 1);
    return r < 0 ? r : syscall_chdir(path);
}

static intptr_t change_dir_fd(uintptr_t fd) {
    int32_t kfd = proc_fd(self()->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    const char *path = kfd < 0 ? NULL : vfs_fd_path(kfd);
    return path ? syscall_chdir(path) : -ZX_ENOTDIR;
}

static intptr_t sync_fd(uintptr_t fd) {
    int32_t kfd = proc_fd(self()->proc, fd);
    return kfd == TASK_FD_FREE ? -ZX_EBADF : kfd < 0 ? -ZX_EINVAL : vfs_fsync(kfd);
}

/* Girdinin türü yazılmaz (0: bilinmiyor): isteyen stat ile bakar. Yer, klasördeki kaçıncı girdi olduğudur */
static intptr_t read_dir(uintptr_t fd, uintptr_t to, uintptr_t size) {
    int32_t kfd = proc_fd(self()->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    if (kfd < 0 || vfs_node_type(vfs_get_node(kfd)) != VFS_DIRECTORY) return -ZX_ENOTDIR;
    int32_t at = vfs_lseek(kfd, 0, ZX_SEEK_CUR);
    uintptr_t done = 0;
    for (const struct dirent *d; at >= 0 && (d = vfs_readdir(kfd, (uint32_t)at)) != NULL; at++) {
        struct { uint64_t ino, next; uint16_t len; char type, name[VFS_MAX_NAME_LEN + 8]; } __attribute__((packed)) e;
        uint32_t n = 0;
        for (; d->name[n] && n < VFS_MAX_NAME_LEN - 1; n++) e.name[n] = d->name[n];
        uint32_t len = (19 + n + 1 + 7) & ~7u;
        if (len > size - done) { if (!done) return -ZX_EINVAL; break; }
        while (19 + n < len) e.name[n++] = '\0';
        e.ino = d->ino ? d->ino : 1;             /* 0: silinmiş girdi sayılır */
        e.next = (uint64_t)at + 1;
        e.len = (uint16_t)len;
        e.type = 0;
        if (put(to + done, &e, len) < 0) return -ZX_EFAULT;
        done += len;
    }
    vfs_lseek(kfd, at, ZX_SEEK_SET);
    return (intptr_t)done;
}

typedef struct {
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, pad;
    uint64_t rdev, size, blksize, blocks;
    uint64_t atime[2], mtime[2], ctime[2];
    uint64_t unused[3];
} stat_t;
_Static_assert(sizeof(stat_t) == 144, "struct stat");

static void fill_stat(stat_t *s, const struct zx_stat *z, uint32_t rdev) {
    *s = (stat_t){ .dev = 1, .rdev = rdev, .ino = z->st_ino, .nlink = z->st_nlink, .mode = z->st_mode, .uid = LINUX_UID, .gid = LINUX_UID,
                   .size = z->st_size, .blksize = 4096, .blocks = ((uint64_t)z->st_size + 511) / 512 };
}

/* İzin, sahip ve zaman tutan dosya sistemi: 1 | 0 (tutmuyor) | -errno */
static int fill_disk(stat_t *s, vfs_node_t *node) {
    vfs_attr_t a;
    if (!node || !node->ops || !node->ops->getattr) return 0;
    int r = node->ops->getattr(node, &a);
    if (r < 0) return r;
    *s = (stat_t){ .dev = 2, .ino = node->inode, .nlink = a.links, .mode = a.mode, .uid = a.uid, .gid = a.gid, .blksize = 4096, .blocks = a.sectors,
                   .size = (a.mode & ZX_S_IFMT) == ZX_S_IFDIR ? (uint64_t)a.sectors * 512 : node->length,
                   .atime = { a.atime }, .mtime = { a.mtime }, .ctime = { a.ctime } };
    return 1;
}

static int stat_fd(uintptr_t fd, stat_t *s) {
    struct zx_stat z;
    uint32_t uid, rdev = 0;
    int32_t kfd = proc_fd(self()->proc, fd);
    int r = kfd >= 0 ? fill_disk(s, vfs_get_node(kfd)) : 0;
    if (r) return r < 0 ? r : 0;
    r = kfd >= 0 && linuxfs_stat(vfs_get_node(kfd), &z, &uid, &rdev) == 0 ? 0 : syscall_fstat(fd, &z);
    if (r < 0) return r;
    if (linux_is_socket(fd)) z.st_mode = 0140777;
    fill_stat(s, &z, rdev);
    return 0;
}

/* link: son bağ izlenmez (lstat). 0 | -errno */
static int stat_path(int32_t dir, uintptr_t upath, int link, stat_t *s) {
    char path[PATH_MAX], to[PATH_MAX];
    struct zx_stat z;
    uint32_t uid, rdev = 0;
    int n = resolve(dir, upath, !link, path);
    if (n < 0) return n;
    const char *v = special(path);
    if (v && link && linuxfs_readlink(v, to) >= 0) {
        z = (struct zx_stat){ .st_ino = 1, .st_mode = 0120777, .st_nlink = 1 };
        fill_stat(s, &z, 0);
        return 0;
    }
    if ((n = follow(path)) < -1) return n + 1;
    if (n >= 0) return stat_fd((uintptr_t)n, s);
    if ((v = special(path)) != NULL) {
        vfs_node_t *node = linuxfs_lookup(v);
        if (!node) return vfs_lookup_error();
        n = linuxfs_stat(node, &z, &uid, &rdev);
        linuxfs_release(node);
        if (n < 0) return -ZX_ENOENT;
    } else {
        if ((n = sec_check_path(path, 0)) < 0) return n;
        vfs_node_t *node = vfs_lookup_link(path);
        if (!node) return vfs_lookup_error();
        if ((n = fill_disk(s, node)) != 0) return n < 0 ? n : 0;
        if ((n = syscall_stat(path, &z)) < 0) return n;
    }
    fill_stat(s, &z, rdev);
    return 0;
}

static int stat_any(int32_t dir, uintptr_t upath, uint32_t flags, stat_t *s) {
    uint8_t first;
    if ((flags & AT_EMPTY) && dir != AT_FDCWD && (!upath || (get(&first, upath, 1) == 0 && !first))) return stat_fd((uintptr_t)dir, s);
    return stat_path(dir, upath, (flags & 0x100) != 0, s);
}

static intptr_t stat_at(int32_t dir, uintptr_t upath, uintptr_t to, uint32_t flags) {
    stat_t s;
    int r = stat_any(dir, upath, flags, &s);
    return r < 0 ? r : put(to, &s, sizeof(s));
}

static intptr_t stat_x(int32_t dir, uintptr_t upath, uint32_t flags, uintptr_t to) {
    struct {
        uint32_t mask, blksize; uint64_t attributes; uint32_t nlink, uid, gid; uint16_t mode, pad;
        uint64_t ino, size, blocks, attributes_mask;
        struct { int64_t sec; uint32_t ns, pad; } atime, btime, ctime, mtime;
        uint32_t rdev[2], dev[2];
        uint64_t rest[14];
    } x = { 0 };
    _Static_assert(sizeof(x) == 256, "struct statx");
    stat_t s;
    int r = stat_any(dir, upath, flags, &s);
    if (r < 0) return r;
    x.mask = 0x7FF;                              /* temel alanlar; doğum zamanı yok */
    x.blksize = (uint32_t)s.blksize;
    x.nlink = (uint32_t)s.nlink;
    x.uid = s.uid; x.gid = s.gid; x.mode = (uint16_t)s.mode;
    x.ino = s.ino; x.size = s.size; x.blocks = s.blocks;
    x.atime.sec = (int64_t)s.atime[0]; x.mtime.sec = (int64_t)s.mtime[0]; x.ctime.sec = (int64_t)s.ctime[0];
    x.rdev[0] = (uint32_t)(s.rdev >> 8) & 0xFFF;
    x.rdev[1] = (uint32_t)((s.rdev & 0xFF) | ((s.rdev >> 12) & 0xFFF00));
    x.dev[1] = (uint32_t)s.dev;
    return put(to, &x, sizeof(x));
}

static intptr_t access_at(int32_t dir, uintptr_t upath, uint32_t want) {
    stat_t s;
    char path[PATH_MAX];
    if (want & ~7u) return -ZX_EINVAL;
    int r = stat_path(dir, upath, 0, &s);
    if (r < 0 || !want || s.dev != 2) return r;
    uint32_t has = s.uid == LINUX_UID ? s.mode >> 6 : s.gid == LINUX_UID ? s.mode >> 3 : s.mode;
    if ((has & want) != want) return -ZX_EACCES;
    return want & 2 && (r = resolve(dir, upath, 1, path)) == 0 ? sec_check_path(path, 1) : r;
}

/* ── İzin, sahip, zaman ─────────────────────────────────────────────────── */

/* upath 0: dir açık dosyanın numarası */
static intptr_t change_attr(int32_t dir, uintptr_t upath, int last, const vfs_attr_t *to, uint32_t what) {
    if (!upath) {
        int32_t kfd = proc_fd(self()->proc, (uintptr_t)dir);
        return kfd == TASK_FD_FREE ? -ZX_EBADF : kfd < 0 ? -ZX_EPERM : set_attr(vfs_get_node(kfd), vfs_fd_path(kfd), to, what);
    }
    char path[PATH_MAX];
    int r = resolve(dir, upath, last, path);
    if (r < 0) return r;
    if (special(path)) return -ZX_EPERM;
    vfs_node_t *node = vfs_lookup_link(path);
    return node ? set_attr(node, path, to, what) : vfs_lookup_error();
}

static intptr_t change_mode(int32_t dir, uintptr_t upath, uint32_t mode) {
    vfs_attr_t a = { .mode = mode & 07777u };
    return change_attr(dir, upath, 1, &a, VFS_SET_MODE);
}

/* Tek kullanıcı var: dosya ancak ona (zaten onun olana) verilebilir; -1: değişmez */
static intptr_t change_owner(int32_t dir, uintptr_t upath, int last, uint32_t uid, uint32_t gid) {
    vfs_attr_t a = { .uid = uid, .gid = gid };
    if ((uid != LINUX_UID && uid != 0xFFFFFFFFu) || (gid != LINUX_UID && gid != 0xFFFFFFFFu)) return -ZX_EPERM;
    return change_attr(dir, upath, last, &a, gid != 0xFFFFFFFFu ? VFS_SET_GID : 0);
}

static intptr_t change_times(int32_t dir, uintptr_t upath, uintptr_t utimes, uint32_t flags) {
    uint64_t t[4] = { 0, 0x3FFFFFFF, 0, 0x3FFFFFFF };                       /* UTIME_NOW */
    uint32_t now = (uint32_t)(unix_ns() / NS), what = 0;
    vfs_attr_t a = { 0 };
    if (flags & ~0x100u) return -ZX_EINVAL;
    if (utimes && get(t, utimes, sizeof(t)) < 0) return -ZX_EFAULT;
    for (int i = 0; i < 2; i++) {
        uint64_t sec = t[i * 2], ns = t[i * 2 + 1];
        if (ns == 0x3FFFFFFE) continue;                                     /* UTIME_OMIT */
        if (ns == 0x3FFFFFFF) sec = now;
        else if (ns >= NS || sec > 0xFFFFFFFFu) return -ZX_EINVAL;
        *(i ? &a.mtime : &a.atime) = (uint32_t)sec;
        what |= i ? VFS_SET_MTIME : VFS_SET_ATIME;
    }
    return change_attr(dir, upath, !(flags & 0x100), &a, what);
}

/* upath 0: fd */
static intptr_t volume_info(uintptr_t upath, uintptr_t fd, uintptr_t to) {
    struct { uint64_t type, bsize, blocks, bfree, bavail, files, ffree, fsid, namelen, frsize, flags, spare[4]; } s = { 0 };
    _Static_assert(sizeof(s) == 120, "struct statfs");
    stat_t st;
    ext2_usage_t u;
    int r = upath ? stat_path(AT_FDCWD, upath, 0, &st) : stat_fd(fd, &st);
    if (r < 0) return r;
    s.namelen = VFS_MAX_NAME_LEN - 1;
    s.bsize = s.frsize = 4096;
    if (st.dev == 2 && ext2_usage(LINUX_ROOT, &u) == 0) {
        s.type = 0xEF53; s.bsize = s.frsize = u.block_size;
        s.blocks = u.blocks; s.bfree = s.bavail = u.free_blocks;
        s.files = u.inodes; s.ffree = u.free_inodes;
        s.flags = u.read_only ? 0x21 : 0x20;
    } else s.type = 0x01021994;                  /* tmpfs: diskte yer tutmaz */
    return put(to, &s, sizeof(s));
}

static intptr_t set_umask(uint32_t mask) {
    uint32_t old = self()->proc->linux_umask;
    self()->proc->linux_umask = (uint16_t)(mask & 0777);
    return (intptr_t)old;
}

/* Paylaşılan belleğin sayfaları şimdi ayrılır: sonraki dokunuşta RAM bitmiş olmaz. Diskteki dosyada
 * yer ayırma yoktur; -EOPNOTSUPP alan C kütüphanesi dosyayı kendisi doldurur */
static intptr_t allocate_file(uintptr_t fd, uint32_t mode, int64_t from, int64_t len) {
    task_t *t = self();
    int32_t kfd = proc_fd(t->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    vfs_node_t *node = kfd < 0 ? NULL : vfs_get_node(kfd);
    if (from < 0 || len <= 0) return -ZX_EINVAL;
    if (vfs_node_type(node) != VFS_FILE) return -ZX_ESPIPE;
    if ((vfs_fd_flags(kfd) & ZX_O_ACCMODE) == ZX_O_RDONLY) return -ZX_EBADF;
    if (mode || !shm_is(node)) return -ZX_EOPNOTSUPP;
    if (len > ZX_SHM_MAX || from > ZX_SHM_MAX - len) return -ZX_EFBIG;
    if (vfs_fd_ref(kfd) < 0) return -ZX_ENOMEM;
    t->held_fd = kfd + 1;                                  /* aşağıda kesmelere pencere açılır */
    uint32_t old = (uint32_t)node->length, end = (uint32_t)(from + len);
    int r = end > old ? shm_resize(node, end) : 0;
    for (uint32_t page = (uint32_t)from / VMM_PAGE_SIZE; r == 0 && page <= (end - 1) / VMM_PAGE_SIZE; page++) {
        if (!(page & 63u)) cpu_irq_window();
        if (!shm_frame(node, page)) r = -ZX_ENOSPC;
    }
    if (r < 0 && end > old) shm_resize(node, old);
    task_drop_held(t);
    return r;
}

static intptr_t truncate_path(uintptr_t upath, uintptr_t size) {
    intptr_t fd = open_at(AT_FDCWD, upath, 1, 0), r;
    if (fd < 0) return fd;
    r = syscall_native(ZX_SYS_FTRUNCATE, (uintptr_t)fd, size, 0);
    syscall_native(SYS_CLOSE, (uintptr_t)fd, 0, 0);
    return r;
}

static intptr_t readlink_at(int32_t dir, uintptr_t upath, uintptr_t to, uintptr_t size) {
    char path[PATH_MAX];
    int r = resolve(dir, upath, 0, path);
    if (r < 0) return r;
    char target[PATH_MAX];
    const char *app = self()->proc->app, *v = visible(app), *in = special(path);
    if (!v) v = app;
    if (in && !is_self(path)) {
        if ((r = linuxfs_readlink(in, target)) < 0) return r;
        v = target;
    } else if (!in) {
        vfs_node_t *node = vfs_lookup_link(path);
        if (!node) return vfs_lookup_error();
        if (!node->ops || !node->ops->readlink) return -ZX_EINVAL;      /* var ama bağ değil */
        r = node->ops->readlink(node, target, sizeof(target) - 1);
        if (r < 0) return r;
        target[r] = '\0';
        v = target;
    }
    uint32_t n = kstrlen(v);
    if (!size) return -ZX_EINVAL;
    if (n > size) n = (uint32_t)size;
    r = put(to, v, n);
    return r < 0 ? r : (intptr_t)n;
}

static intptr_t get_cwd(uintptr_t to, uintptr_t size) {
    const char *v = cwd();
    uint32_t n = kstrlen(v) + 1;
    if (size < n) return -ZX_ERANGE;
    int r = put(to, v, n);
    return r < 0 ? r : (intptr_t)n;
}

/* ── Okuma ve yazma ─────────────────────────────────────────────────────── */

/* readv / writev: parça parça. Dizi her turda yeniden okunur, çağrı uyuyabilir */
static intptr_t rw_vector(uint32_t call, uintptr_t fd, uintptr_t uvec, uintptr_t count) {
    intptr_t done = 0;
    if (count > 1024) return -ZX_EINVAL;
    if (proc_fd(self()->proc, fd) == TASK_FD_FREE) return -ZX_EBADF;
    for (uintptr_t i = 0; i < count; i++) {
        uint64_t v[2];
        intptr_t r = get(v, uvec + i * sizeof(v), sizeof(v));
        if (r == 0 && v[1]) r = syscall_native(call, fd, v[0], v[1]);
        if (r < 0) return done ? done : r;
        done += r;
        if ((uint64_t)r < v[1]) break;
    }
    return done;
}

static intptr_t rw_at(uintptr_t fd, uintptr_t buf, uintptr_t len, uintptr_t off, int write) {
    if ((intptr_t)off < 0) return -ZX_EINVAL;
    struct zx_pio p = { .buf = buf, .len = len, .off = off };
    return syscall_pio(fd, &p, write);
}

static intptr_t seek(uintptr_t fd, intptr_t off, uintptr_t whence) {
    if (off != (int32_t)off || whence > 2) return -ZX_EINVAL;
    return syscall_native(ZX_SYS_LSEEK, fd, (uintptr_t)off, whence);
}

static intptr_t make_pipe(uintptr_t to, uint32_t flags) {
    int32_t fd[2];
    if (flags & ~0x80800u) return -ZX_EINVAL;
    if (!syscall_user_ok(to, sizeof(fd), 1)) return -ZX_EFAULT;
    if (syscall_native(SYS_PIPE, to, 0, 0) < 0) return -ZX_EMFILE;
    if (get(fd, to, sizeof(fd)) < 0) return -ZX_EFAULT;
    for (int i = 0; i < 2; i++) {
        if (flags & 0x80000) syscall_native(ZX_SYS_FCNTL, (uintptr_t)fd[i], ZX_F_SETFD, ZX_FD_CLOEXEC);
        if (flags & 0x800)   syscall_native(ZX_SYS_FCNTL, (uintptr_t)fd[i], ZX_F_SETFL, ZX_O_NONBLOCK);
    }
    return 0;
}

/* İlk beş komutun ve DUPFD_CLOEXEC'in numaraları ZeruX'unkilerle aynıdır; kilitler (F_SETLK) yok */
/* fcntl kilitleri: 5-7 GETLK, SETLK, SETLKW (sahibi işlem); 36-38 aynısı, sahibi açık dosya (OFD). Birbirini
 * bekleyen işlemler ayırt edilmez: EDEADLK yerine beklerler */
static intptr_t range_lock(uintptr_t fd, uint32_t cmd, uintptr_t uarg) {
    struct { int16_t type, whence; int32_t pad; int64_t start, len; int32_t pid, pad2; } f;
    task_t *t = self();
    int32_t kfd = proc_fd(t->proc, fd);
    vfs_node_t *node = kfd < 0 ? NULL : vfs_get_node(kfd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    if (get(&f, uarg, sizeof(f)) < 0) return -ZX_EFAULT;
    if (!node || vfs_node_type(node) != VFS_FILE || f.type < 0 || f.type > 2 || f.whence < 0 || f.whence > 2) return -ZX_EINVAL;
    int open = cmd >= 36, what = (int)(cmd - (open ? 36 : 5));
    if (open && f.pid) return -ZX_EINVAL;
    int64_t from = f.whence == 0 ? 0 : f.whence == 1 ? (int64_t)vfs_lseek(kfd, 0, ZX_SEEK_CUR) : (int64_t)node->length;
    if (f.start > 0x7FFFFFFFFFFFFFFFll - from || f.len < -0x7FFFFFFFFFFFFFFFll) return -ZX_EOVERFLOW;
    from += f.start;
    if (f.len < 0) from += f.len;
    if (from < 0) return -ZX_EINVAL;
    uint64_t first = (uint64_t)from, last = !f.len ? FILELOCK_END : first + (uint64_t)(f.len < 0 ? -f.len : f.len) - 1;
    uint32_t owner = open ? FILELOCK_OPEN(kfd) : FILELOCK_PROC(t->proc->pid), acc = vfs_fd_flags(kfd) & ZX_O_ACCMODE;
    if (what == 0) {
        filelock_t l = { f.type, 0, first, last };
        if (f.type == FILELOCK_NONE) return -ZX_EINVAL;
        if (!filelock_test(node, owner, &l)) f.type = FILELOCK_NONE;
        else {
            f.type = (int16_t)l.type; f.whence = 0;
            f.start = (int64_t)l.first; f.len = l.last == FILELOCK_END ? 0 : (int64_t)(l.last - l.first + 1);
            f.pid = l.owner & 1 ? (int32_t)(l.owner >> 1) : -1;
        }
        return put(uarg, &f, sizeof(f));
    }
    if ((f.type == FILELOCK_READ && acc == ZX_O_WRONLY) || (f.type == FILELOCK_WRITE && acc == ZX_O_RDONLY)) return -ZX_EBADF;
    if (what == 1) return filelock_set(node, 0, owner, f.type, first, last);
    if (vfs_fd_ref(kfd) < 0) return -ZX_EBADF;
    t->held_fd = kfd + 1;
    int r = filelock_wait(node, 0, owner, f.type, first, last);
    task_drop_held(t);
    return r;
}

static intptr_t whole_lock(uintptr_t fd, uint32_t op) {
    task_t *t = self();
    int32_t kfd = proc_fd(t->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    vfs_node_t *node = kfd < 0 ? NULL : vfs_get_node(kfd);
    uint32_t how = op & ~4u;
    if (!node || (how != 1 && how != 2 && how != 8)) return -ZX_EINVAL;
    int type = how == 1 ? FILELOCK_READ : how == 2 ? FILELOCK_WRITE : FILELOCK_NONE;
    if (op & 4) return filelock_set(node, 1, FILELOCK_OPEN(kfd), type, 0, FILELOCK_END);
    if (vfs_fd_ref(kfd) < 0) return -ZX_EBADF;
    t->held_fd = kfd + 1;
    int r = filelock_wait(node, 1, FILELOCK_OPEN(kfd), type, 0, FILELOCK_END);
    task_drop_held(t);
    return r;
}

static intptr_t fcntl(uintptr_t fd, uintptr_t cmd, uintptr_t arg) {
    if ((cmd >= 5 && cmd <= 7) || (cmd >= 36 && cmd <= 38)) return range_lock(fd, (uint32_t)cmd, arg);
    if (cmd == ZX_F_SETFL) arg = open_flags((uint32_t)arg & 0xC00);
    intptr_t r = syscall_native(ZX_SYS_FCNTL, fd, cmd, arg);
    if (cmd != ZX_F_GETFL || r < 0) return r;
    return (r & 3) | (r & ZX_O_APPEND ? 0x400 : 0) | (r & ZX_O_NONBLOCK ? 0x800 : 0);
}

static intptr_t dup3(uintptr_t fd, uintptr_t to, uintptr_t flags) {
    if (fd == to || (flags & ~(uintptr_t)0x80000)) return -ZX_EINVAL;
    intptr_t r = syscall_native(ZX_SYS_DUP2, fd, to, 0);
    if (r >= 0 && flags) proc_set_cloexec(self()->proc, (uint32_t)to, 1);
    return r;
}

/* getresuid, getresgid */
static int same_id(uintptr_t id) { return (uint32_t)id == LINUX_UID || (uint32_t)id == 0xFFFFFFFFu; }

static intptr_t three_ids(uintptr_t a, uintptr_t b, uintptr_t c) {
    uint32_t id = LINUX_UID;
    return put(a, &id, 4) < 0 || put(b, &id, 4) < 0 || put(c, &id, 4) < 0 ? -ZX_EFAULT : 0;
}

/* prctl: yalnızca thread'in adı */
static intptr_t process_control(uintptr_t op, uintptr_t arg) {
    task_t *t = self();
    char name[16];
    if (op == 15) {
        uint32_t i = 0;
        for (; i < 15 && i < TASK_NAME_MAX_LEN - 1; i++) {
            if (get(&name[i], arg + i, 1) < 0) return -ZX_EFAULT;
            if (!name[i]) break;
        }
        name[i] = '\0';
        for (uint32_t k = 0; k <= i; k++) t->name[k] = name[k];
        return 0;
    }
    if (op != 16) return -ZX_EINVAL;
    for (uint32_t i = 0, end = 0; i < 16; i++) { if (!t->name[i]) end = 1; name[i] = end || i == 15 ? '\0' : t->name[i]; }
    return put(arg, name, 16);
}

/* ── Birden çok dosyayı bekleme ─────────────────────────────────────────── */

/* timespec (unit 1) ya da timeval (unit 1000) -> ms, yukarı yuvarlanır; adres 0 ise -1: süresiz */
static intptr_t timeout_of(uintptr_t from, uint64_t unit, int32_t *ms) {
    uint64_t t[2];
    *ms = -1;
    if (!from) return 0;
    if (get(t, from, sizeof(t)) < 0) return -ZX_EFAULT;
    if (t[0] >> 63 || t[1] >= NS / unit) return -ZX_EINVAL;
    uint64_t v = t[0] > 0x7FFFFFFFu / 1000 ? 0x7FFFFFFFu : t[0] * 1000 + (t[1] * unit + 999999) / 1000000;
    *ms = v > 0x7FFFFFFFu ? 0x7FFFFFFF : (int32_t)v;
    return 0;
}

/* ppoll, pselect6, epoll_pwait: yalnızca bu çağrı boyunca geçerli sinyal maskesi */
static intptr_t call_mask(uintptr_t mask, uintptr_t size) {
    uint64_t m;
    if (!mask) return 0;
    if (size != 8) return -ZX_EINVAL;
    if (get(&m, mask, 8) < 0) return -ZX_EFAULT;
    linux_signal_mask_for_call(m);
    return 0;
}

static intptr_t ppoll(const registers_t *r) {
    int32_t ms;
    intptr_t e = timeout_of(r->rdx, 1, &ms);
    if (e == 0) e = call_mask(r->r10, r->r8);
    return e < 0 ? e : syscall_native(ZX_SYS_POLL, r->rdi, r->rsi, (uintptr_t)(intptr_t)ms);
}

/* sets: okunabilir, yazılabilir, olağandışı (hiç olmaz) */
static intptr_t select(int32_t n, const uintptr_t sets[3], int32_t ms) {
    uint64_t want[3][TASK_MAX_FDS / 64] = { { 0 } }, got[3][TASK_MAX_FDS / 64];
    if (n < 0) return -ZX_EINVAL;
    if (n > TASK_MAX_FDS) n = TASK_MAX_FDS;
    uint32_t bytes = ((uint32_t)n + 63) / 64 * 8;
    uint64_t start = timer_get_ns();
    for (int k = 0; k < 3; k++) if (sets[k] && bytes && get(want[k], sets[k], bytes) < 0) return -ZX_EFAULT;
    for (;;) {
        int32_t count = 0;
        uint32_t step = 1000;
        for (int k = 0; k < 3; k++) for (uint32_t i = 0; i < bytes / 8; i++) got[k][i] = 0;
        for (int32_t fd = 0; fd < n; fd++) {
            uint64_t bit = 1ull << (fd % 64);
            int in = (want[0][fd / 64] & bit) != 0, out = (want[1][fd / 64] & bit) != 0;
            if (!in && !out && !(want[2][fd / 64] & bit)) continue;
            int re = syscall_poll_one(fd, (in ? ZX_POLLIN : 0) | (out ? ZX_POLLOUT : 0));
            if (re & ZX_POLLNVAL) return -ZX_EBADF;
            if (in && (re & (ZX_POLLIN | ZX_POLLHUP | ZX_POLLERR))) { got[0][fd / 64] |= bit; count++; }
            if (out && (re & (ZX_POLLOUT | ZX_POLLERR)))            { got[1][fd / 64] |= bit; count++; }
            if (proc_fd(self()->proc, (uint32_t)fd) == TASK_FD_CONSOLE_IN) step = 10;      /* konsolun bekleme kuyruğu yok */
        }
        uint32_t left = ms < 0 ? step : timer_left_ms(start, (uint32_t)ms);
        if (count || !left) {
            for (int k = 0; k < 3; k++) if (sets[k] && bytes && put(sets[k], got[k], bytes) < 0) return -ZX_EFAULT;
            return count;
        }
        if (poll_wait(left < step ? left : step) < 0) return -ZX_EINTR;
    }
}

/* select (timeval) ve pselect6 (timespec + maske); ikisinde de kalan süre geri yazılır */
static intptr_t select_call(const registers_t *r, int p) {
    const uintptr_t sets[3] = { r->rsi, r->rdx, r->r10 };
    uint64_t unit = p ? 1 : 1000, mask[2] = { 0, 0 };
    int32_t ms;
    intptr_t e = timeout_of(r->r8, unit, &ms);
    if (e == 0 && p && r->r9) e = get(mask, r->r9, sizeof(mask));
    if (e == 0) e = call_mask(mask[0], mask[1]);
    if (e < 0) return e;
    uint64_t start = timer_get_ns();
    e = select((int32_t)r->rdi, sets, ms);
    if (r->r8) {
        uint64_t passed = (timer_get_ns() - start) / 1000000, left = (uint32_t)ms > passed ? (uint32_t)ms - passed : 0;
        uint64_t t[2] = { left / 1000, left % 1000 * 1000000ull / unit };
        put(r->r8, t, sizeof(t));
    }
    return e;
}

static intptr_t epoll_control(uintptr_t ep, uintptr_t op, uintptr_t fd, uintptr_t uevent) {
    struct zx_epoll_event e = { 0, 0 };                                              /* Linux'unkiyle aynı düzen */
    if (op != ZX_EPOLL_CTL_DEL && get(&e, uevent, sizeof(e)) < 0) return -ZX_EFAULT;
    struct zx_epoll_ctl c = { .fd = (int32_t)fd, .events = e.events & ~0x30000000u, .data = e.data };      /* EXCLUSIVE, WAKEUP: ipucu */
    return syscall_epoll_ctl(ep, op, &c);
}

static intptr_t epoll_wait(const registers_t *r, int p) {
    intptr_t e = p ? call_mask(r->r8, r->r9) : 0;
    struct zx_epoll_wait w = { .events = r->rsi, .max = (int32_t)r->rdx, .timeout_ms = (int32_t)r->r10 };
    return e < 0 ? e : syscall_epoll_wait(r->rdi, &w);
}

static intptr_t new_fd(uintptr_t kind, uintptr_t count, uintptr_t flags) {
    if (flags & ~(uintptr_t)(kind == ZX_FD_EVENTFD ? 0x80801 : 0x80000)) return -ZX_EINVAL;
    return syscall_native(ZX_SYS_FD_NEW, kind, count, open_flags((uint32_t)flags & 0x80800) | (flags & 1 ? ZX_EFD_SEMAPHORE : 0));
}

/* Mühürleme (MFD_ALLOW_SEALING) yok: isteyen EINVAL alır, mühürsüz dener */
static intptr_t memfd(uintptr_t name, uintptr_t flags) {
    uint8_t c;
    if (flags & ~(uintptr_t)1) return -ZX_EINVAL;
    if (get(&c, name, 1) < 0) return -ZX_EFAULT;
    intptr_t fd = syscall_native(ZX_SYS_SHM, ZX_SHM_CREATE, 0, 0);
    if (fd >= 0 && flags) proc_set_cloexec(self()->proc, (uint32_t)fd, 1);
    return fd;
}

/* ── Bellek ─────────────────────────────────────────────────────────────── */

/* vfork'un çocuğu babasının belleğini kullanır, bölge listesi ise kendi kopyasıdır: haritayı değiştiremez */
static int borrowed(void) { return self()->proc->vfork_tid != 0; }

static intptr_t map(const registers_t *r) {
    if (borrowed()) return -ZX_ENOMEM;
    /* Kabul edilip etkisiz kalanlar: DENYWRITE, EXECUTABLE, LOCKED, POPULATE, NONBLOCK, STACK */
    uint32_t flags = (uint32_t)r->r10 & ~0x3B800u;
    if (r->r10 & 0x20000) flags |= ZX_MAP_NORESERVE;                  /* thread yığını: 8 MB ayrılır, birkaç sayfası kullanılır */
    struct zx_mmap m = { .addr = r->rdi, .len = r->rsi, .prot = (uint32_t)r->rdx, .flags = flags,
                         .fd = (int32_t)r->r8, .offset = r->r9 };
    return syscall_mmap(&m);
}

static intptr_t protect(uintptr_t addr, uintptr_t len, uintptr_t prot) {
    if (prot & ~(uintptr_t)ZX_PROT_ALL) return -ZX_EINVAL;
    if (borrowed()) return -ZX_ENOMEM;
    if (addr >= VMM_MMAP_BASE) return syscall_native(ZX_SYS_MPROTECT, addr, len, prot);
    return len ? syscall_mprotect_image(addr, len, (uint32_t)prot) : 0;
}

/* ── Zaman ──────────────────────────────────────────────────────────────── */

static int clock_now(uintptr_t id, uint64_t *ns) {
    switch (id) {
        case 0: case 5: *ns = unix_ns(); return 0;                      /* REALTIME, REALTIME_COARSE */
        case 1: case 4: case 6: case 7: *ns = timer_get_ns(); return 0; /* MONOTONIC, RAW, COARSE, BOOTTIME */
        default: return -ZX_EINVAL;                                     /* işlemci süresi sayaçları: henüz yok */
    }
}

static intptr_t clock_get(uintptr_t id, uintptr_t to) {
    uint64_t ns;
    int r = clock_now(id, &ns);
    uint64_t ts[2] = { r ? 0 : ns / NS, r ? 0 : ns % NS };
    return r < 0 ? r : put(to, ts, sizeof(ts));
}

static intptr_t seconds(uintptr_t to) {
    int64_t s = (int64_t)(unix_ns() / NS);
    return to && put(to, &s, 8) < 0 ? -ZX_EFAULT : (intptr_t)s;
}

static intptr_t time_of_day(uintptr_t to) {
    uint64_t ns = unix_ns(), tv[2] = { ns / NS, ns % NS / 1000 };
    return to ? put(to, tv, sizeof(tv)) : 0;
}

/* absolute: verilen an gelene dek. Sinyal keserse göreli uykunun kalanı left'e yazılır */
static intptr_t clock_step(uintptr_t id, uintptr_t to) {
    uint64_t ns, ts[2] = { 0, 1 };                                /* saat TSC'den okunur */
    int r = clock_now(id, &ns);
    return r < 0 || !to ? r : put(to, ts, sizeof(ts));
}

static intptr_t sleep_until(uintptr_t id, int absolute, uintptr_t uts, uintptr_t left) {
    uint64_t ts[2], now;
    int r = clock_now(id, &now);
    if (r == 0) r = get(ts, uts, sizeof(ts));
    if (r < 0) return r;
    if (ts[1] >= NS || ts[0] > 0x7FFFFFFFu) return -ZX_EINVAL;
    uint64_t want = ts[0] * NS + ts[1], start = now;
    for (uint64_t end = absolute ? want : start + want; now < end && !self()->proc->exiting; clock_now(id, &now)) {
        uint64_t ms = (end - now + 999999) / 1000000;
        if (task_sleep_signal(ms > 1000000 ? 1000000 : (uint32_t)ms) == 0) continue;
        clock_now(id, &now);
        ts[0] = now < end ? (end - now) / NS : 0;
        ts[1] = now < end ? (end - now) % NS : 0;
        if (!absolute && left) put(left, ts, sizeof(ts));
        return -ZX_EINTR;
    }
    return 0;
}

/* ── Thread ve işlem ────────────────────────────────────────────────────── */

static intptr_t arch_prctl(uintptr_t op, uintptr_t addr) {
    uint64_t tls = self()->tls, gs = self()->gs;
    if (op == 0x1002) return syscall_native(ZX_SYS_THREAD, ZX_THREAD_TLS, addr, 0);     /* ARCH_SET_FS */
    if (op == 0x1003) return put(addr, &tls, sizeof(tls));                              /* ARCH_GET_FS */
    if (op == 0x1004) return put(addr, &gs, sizeof(gs));                                /* ARCH_GET_GS */
    if (op == 0x1001) {                                                                 /* ARCH_SET_GS: belleğe bakılmaz, yalnızca sınıra */
        if (addr >= VMM_MMAP_END) return -ZX_EPERM;
        self()->gs = addr;
        arch_set_gs(addr);
        return 0;
    }
    return -ZX_EINVAL;
}

/* clone: işlem (fork), vfork ya da thread. Yalnızca bazı şeyleri paylaşan karışımlar yok. Alt bayt: bitiş sinyali */
static intptr_t clone(const registers_t *r, uint32_t flags, uintptr_t sp, uintptr_t parent_tid, uintptr_t child_tid, uintptr_t tls) {
    static const uint32_t THREAD = CLONE_VM | CLONE_THREAD | 0xE00u;                 /* FS, FILES, SIGHAND */
    static const uint32_t REST = CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID | 0x40000u | 0xFFu;
    uint32_t kind = flags & ~REST;                                                   /* 0x40000: SYSVSEM */
    if (kind != 0 && kind != (CLONE_VM | CLONE_VFORK) && kind != THREAD) return -ZX_EINVAL;
    if ((sp && !syscall_user_ok(sp - 16, 16, 1)) || (kind == THREAD && !sp)) return -ZX_EINVAL;
    if ((flags & CLONE_SETTLS) && !syscall_user_ok(tls, 8, 1)) return -ZX_EFAULT;
    if ((flags & CLONE_PARENT_SETTID) && !syscall_user_ok(parent_tid, 4, 1)) return -ZX_EFAULT;
    if ((flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID)) && ((child_tid & 3) || !syscall_user_ok(child_tid, 4, 1))) return -ZX_EFAULT;
    task_clone_t c = { .flags = flags, .sp = sp, .child_tid = child_tid, .tls = tls };
    mm_lock();                                            /* başka bir thread mmap'in ortasında olmasın */
    int pid = task_clone(r, &c);
    mm_drop(self());
    if (pid > 0 && (flags & CLONE_PARENT_SETTID)) put(parent_tid, &pid, sizeof(pid));
    if (pid > 0 && (flags & CLONE_VFORK)) task_vfork_wait((uint32_t)pid);
    return pid;
}

static intptr_t execve(registers_t *r) {
    char path[PATH_MAX];
    int e = resolve(AT_FDCWD, r->rdi, 1, path);
    if (e == 0 && !special(path)) e = mode_allows(vfs_lookup(path), 1);
    if (e < 0) return e;
    return syscall_execve(r, is_self(path) ? self()->proc->app : path, r->rsi, r->rdx);
}

/* Çıkış kodu eksi olan program sinyalle bitmiştir (linux.h). Kaynak kullanımı ölçülmüyor: sıfır */
static intptr_t wait4(intptr_t pid, uintptr_t status, uintptr_t options, uintptr_t usage) {
    static const uint8_t ZERO[144];
    if (options & ~(uintptr_t)0xE000000Bu) return -ZX_EINVAL;
    if ((status && !syscall_user_ok(status, 4, 1)) || (usage && !syscall_user_ok(usage, sizeof(ZERO), 1))) return -ZX_EFAULT;
    int32_t code = 0, got = task_wait(pid ? (int32_t)pid : -(int32_t)proc_group(self()->proc), &code, options & 1);
    if (got < 0) return got == -ZX_EINTR ? got : -ZX_ECHILD;
    code = code < 0 ? -code & 0x7F : (code & 0xFF) << 8;
    if (got && status) put(status, &code, sizeof(code));
    if (got && usage) put(usage, ZERO, sizeof(ZERO));
    return got;
}

static intptr_t waitid(uintptr_t type, uintptr_t id, uintptr_t to, uintptr_t options) {
    if (type > 2 || !(options & 4) || (options & ~(uintptr_t)0xE000000Fu)) return -ZX_EINVAL;      /* P_ALL, P_PID, P_PGID; WEXITED */
    if (to && !syscall_user_ok(to, 128, 1)) return -ZX_EFAULT;
    int32_t code = 0, got = task_wait(type == 2 ? -(int32_t)(id ? (uint32_t)id : proc_group(self()->proc)) : type ? (int32_t)id : -1, &code, options & 1);
    if (got < 0) return got == -ZX_EINTR ? got : -ZX_ECHILD;
    int32_t info[32] = { 0 };
    if (got) { info[0] = 17; info[2] = code < 0 ? 2 : 1; info[4] = got; info[5] = LINUX_UID; info[6] = code < 0 ? -code : code & 0xFF; }
    if (to) put(to, info, sizeof(info));
    return 0;
}

/* Programın thread'leri bütün çekirdeklerde çalışabilir */
static intptr_t affinity(uintptr_t size, uintptr_t to) {
    uint64_t mask = (1ull << smp_cpu_online()) - 1;
    if (size < 8 || (size & 7)) return -ZX_EINVAL;
    return put(to, &mask, 8) < 0 ? -ZX_EFAULT : 8;
}

/* Süre sınırı göreli (WAIT) ya da andır (WAIT_BITSET) */
static intptr_t futex(const registers_t *r) {
    uint32_t op = (uint32_t)r->rsi & 0x7F, realtime = (uint32_t)r->rsi & 0x100;
    struct zx_futex f = { .addr = r->rdi, .val = (uint32_t)r->rdx, .timeout_ms = -1, .bits = ~0u };
    if (op == 1 || op == 10) {                           /* WAKE, WAKE_BITSET */
        f.op = ZX_FUTEX_WAKE;
        if (op == 10) f.bits = (uint32_t)r->r9;
        return futex_op(&f);
    }
    if (op != 0 && op != 9) return -ZX_ENOSYS;
    f.op = ZX_FUTEX_WAIT;
    if (op == 9) f.bits = (uint32_t)r->r9;
    if (r->r10) {
        uint64_t ts[2], now = 0;
        int e = get(ts, r->r10, sizeof(ts));
        if (e < 0) return e;
        if (ts[1] >= NS || ts[0] > 0x7FFFFFFFFull) return -ZX_EINVAL;
        uint64_t want = ts[0] * NS + ts[1];
        if (op == 9) clock_now(realtime ? 0 : 1, &now);
        uint64_t ms = want <= now ? 0 : (want - now + 999999) / 1000000;
        f.timeout_ms = ms > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)ms;
    }
    return futex_op(&f);
}

static intptr_t system_info(uintptr_t to) {
    struct { int64_t uptime; uint64_t load[3], total, free, shared, buffer, swap, swap_free; uint16_t procs, pad[3]; uint64_t high[2]; uint32_t unit, pad2; } s = { 0 };
    _Static_assert(sizeof(s) == 112, "struct sysinfo");
    s.uptime = timer_get_uptime_ms() / 1000;
    s.total = pmm_get_total_blocks();
    s.free = pmm_get_free_blocks();
    s.unit = 4096;
    s.procs = (uint16_t)task_count_user(self()->proc->user, 1);
    return put(to, &s, sizeof(s));
}

static intptr_t uname(uintptr_t to) {
    char u[6][65] = { "Linux", "zerux", LINUXFS_RELEASE, "#1 ZeruX", "x86_64", "(none)" };
    return put(to, u, sizeof(u));
}

/* Değiştirmek istenirse reddedilir; okunan sınırlar ZeruX'unkilerdir */
static intptr_t limits(uintptr_t pid, uintptr_t what, uintptr_t set, uintptr_t to) {
    if (pid && pid != self()->proc->pid) return -ZX_ESRCH;
    if (what > 15) return -ZX_EINVAL;
    if (set) return -ZX_EPERM;
    uint64_t v = what == 3 ? USER_STACK_TOP - USER_STACK_LIMIT : what == 7 ? TASK_MAX_FDS : what == 6 ? ZX_THREADS_MAX : ~0ull;
    uint64_t lim[2] = { v, v };                          /* 3: yığın, 6: thread, 7: açık dosya */
    return to ? put(to, lim, sizeof(lim)) : 0;
}

static intptr_t get_random(uintptr_t to, uintptr_t len, uintptr_t flags) {
    intptr_t done = 0;
    if (flags & ~(uintptr_t)7) return -ZX_EINVAL;
    while ((uintptr_t)done < len && done < (1 << 20)) {
        uintptr_t part = len - (uintptr_t)done < 256 ? len - (uintptr_t)done : 256;
        intptr_t r = syscall_native(ZX_SYS_RANDOM, to + (uintptr_t)done, part, flags & 1 ? ZX_RANDOM_NONBLOCK : 0);
        if (r < 0) return done ? done : r;
        done += r;
    }
    return done;
}

/* Ses aygıtı. Yönü ve boyu Linux gibi numaranın içinden okunur */
static intptr_t sound_control(uintptr_t fd, uint32_t op, uintptr_t arg) {
    uint32_t v[4] = { 0, 0, 0, 0 }, size = op >> 16 & 0x3FFF;
    if ((op >> 30 & 1) && get(v, arg, 4) < 0) return -ZX_EFAULT;
    int r = pcm_oss_ioctl(proc_fd(self()->proc, fd), op, v);
    if (r <= 0) return r;
    return (op >> 31) && size ? put(arg, v, (uint32_t)r < size ? (uint32_t)r : size) : 0;
}

/* ioctl: FIONREAD, FIONBIO, FIOCLEX, FIONCLEX, OSS sesi. Uçbirim yok */
static intptr_t io_control(uintptr_t fd, uint32_t op, uintptr_t arg) {
    int32_t v;
    if (proc_fd(self()->proc, fd) == TASK_FD_FREE) return -ZX_EBADF;
    switch (op) {
        case 0x541B:
            v = linux_socket_waiting(fd);
            return v < 0 ? -ENOTTY : put(arg, &v, 4);
        case 0x5421: {
            if (get(&v, arg, 4) < 0) return -ZX_EFAULT;
            intptr_t old = syscall_native(ZX_SYS_FCNTL, fd, ZX_F_GETFL, 0);
            return old < 0 ? old : syscall_native(ZX_SYS_FCNTL, fd, ZX_F_SETFL, v ? (uintptr_t)old | ZX_O_NONBLOCK : (uintptr_t)old & ~(uintptr_t)ZX_O_NONBLOCK);
        }
        case 0x5450: case 0x5451: proc_set_cloexec(self()->proc, (uint32_t)fd, op == 0x5451); return 0;
        default: return (op >> 8 & 0xFF) == 'P' ? sound_control(fd, op, arg) : -ENOTTY;
    }
}

/* Okuyanı kalmayan boruya yazmak SIGPIPE'tır */
static intptr_t wrote(intptr_t r) {
    if (r == -ZX_EPIPE) linux_signal_pipe();
    return r;
}

/* ── Dağıtım ────────────────────────────────────────────────────────────── */

static intptr_t missing(uint32_t n) {
    static uint32_t s_seen[16];                          /* numara başına bir satır */
    if (n >= 512 || !(s_seen[n / 32] >> (n % 32) & 1)) {
        if (n < 512) s_seen[n / 32] |= 1u << (n % 32);
        kinfo("linux", "'%s': call %u is not implemented", self()->name, n);
    }
    return -ZX_ENOSYS;
}

static intptr_t dispatch(registers_t *r) {
    uintptr_t a = r->rdi, b = r->rsi, c = r->rdx, d = r->r10;
    switch ((uint32_t)r->rax) {
        case 0:   return linux_is_socket(a) ? linux_socket_rw1(a, b, c, 0) : syscall_native(SYS_READ, a, b, c);
        case 1:   return linux_is_socket(a) ? linux_socket_rw1(a, b, c, 1) : wrote(syscall_native(SYS_WRITE, a, b, c));
        case 2:   return open_at(AT_FDCWD, a, (uint32_t)b, (uint32_t)c);
        case 3:   return syscall_native(SYS_CLOSE, a, 0, 0);
        case 4:   return stat_at(AT_FDCWD, a, b, 0);
        case 6:   return stat_at(AT_FDCWD, a, b, 0x100);
        case 5:   return stat_at((int32_t)a, 0, b, AT_EMPTY);
        case 7:   return syscall_native(ZX_SYS_POLL, a, b, (uintptr_t)(intptr_t)(int32_t)c);
        case 8:   return seek(a, (intptr_t)b, c);
        case 9:   return map(r);
        case 10:  return protect(a, b, c);
        case 11:  return borrowed() ? -ZX_ENOMEM : syscall_native(ZX_SYS_MUNMAP, a, b, 0);
        case 12:  return borrowed() ? (intptr_t)self()->proc->heap_end : syscall_brk(a);
        case 13: case 14: case 15: case 34: case 36: case 37: case 38: case 62: case 109: case 111: case 112: case 121: case 124: case 127: case 128: case 130: case 131: case 200: case 234:
            return linux_signal_call((uint32_t)r->rax, r);
        case 16:  return io_control(a, (uint32_t)b, c);
        case 17:  return rw_at(a, b, c, d, 0);
        case 18:  return wrote(rw_at(a, b, c, d, 1));
        case 19:  return linux_is_socket(a) ? linux_socket_rw(a, b, c, 0) : rw_vector(SYS_READ, a, b, c);
        case 20:  return linux_is_socket(a) ? linux_socket_rw(a, b, c, 1) : wrote(rw_vector(SYS_WRITE, a, b, c));
        case 21:  return access_at(AT_FDCWD, a, (uint32_t)b);
        case 22:  return make_pipe(a, 0);
        case 23:  return select_call(r, 0);
        case 24:  return syscall_native(SYS_YIELD, 0, 0, 0);
        case 25:  return d & ~(uintptr_t)1 ? -ZX_EINVAL : borrowed() ? -ZX_ENOMEM : syscall_mremap(a, b, c, d & 1);      /* yalnızca MAYMOVE */
        case 26:                                                         /* msync: ortak eşlemeler zaten dosyanın kendi sayfalarıdır */
            return (c & ~(uintptr_t)7) || (c & 5) == 5 ? -ZX_EINVAL : borrowed() ? -ZX_ENOMEM : syscall_native(ZX_SYS_MADVISE, a, b, ZX_MADV_NORMAL);
        case 28:  return borrowed() ? -ZX_ENOMEM : syscall_native(ZX_SYS_MADVISE, a, b, c);
        case 32:  return syscall_native(ZX_SYS_DUP, a, 0, 0);
        case 33:  return syscall_native(ZX_SYS_DUP2, a, b, 0);
        case 35:  return sleep_until(1, 0, a, b);
        case 39:  return (intptr_t)self()->proc->pid;
        case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55:
        case 288: case 307:
            return linux_socket_call((uint32_t)r->rax, r);
        case 285: return allocate_file(a, (uint32_t)b, (int64_t)c, (int64_t)d);
        case 56:  return clone(r, (uint32_t)a, b, c, d, r->r8);
        case 57:  return clone(r, 0, 0, 0, 0, 0);
        case 58:  return clone(r, CLONE_VM | CLONE_VFORK, 0, 0, 0, 0);
        case 59:  return execve(r);
        case 60:  if (self()->proc->threads > 1) task_exit_thread(); task_exit((int32_t)(a & 0xFF)); return 0;
        case 61:  return wait4((int32_t)a, b, c, d);
        case 63:  return uname(a);
        case 72:  return fcntl(a, b, c);
        case 73:  return whole_lock(a, (uint32_t)b);
        case 74: case 75: return sync_fd(a);
        case 76:  return truncate_path(a, b);
        case 77:  return syscall_native(ZX_SYS_FTRUNCATE, a, b, 0);
        case 79:  return get_cwd(a, b);
        case 80:  return change_dir(a);
        case 81:  return change_dir_fd(a);
        case 82:  return rename_at(AT_FDCWD, a, AT_FDCWD, b, 0);
        case 83:  return path_op(AT_FDCWD, a, 0, (uint32_t)b);
        case 84:  return path_op(AT_FDCWD, a, 2, 0);
        case 85:  return open_at(AT_FDCWD, a, 0x241, (uint32_t)b);
        case 86:  return link_at(AT_FDCWD, a, AT_FDCWD, b, 0);
        case 87:  return path_op(AT_FDCWD, a, 1, 0);
        case 88:  return symlink_at(a, AT_FDCWD, b);
        case 89:  return readlink_at(AT_FDCWD, a, b, c);
        case 90:  return a ? change_mode(AT_FDCWD, a, (uint32_t)b) : -ZX_EFAULT;
        case 91:  return change_mode((int32_t)a, 0, (uint32_t)b);
        case 92: case 94: return a ? change_owner(AT_FDCWD, a, r->rax == 92, (uint32_t)b, (uint32_t)c) : -ZX_EFAULT;
        case 93:  return change_owner((int32_t)a, 0, 1, (uint32_t)b, (uint32_t)c);
        case 95:  return set_umask((uint32_t)a);
        case 96:  return time_of_day(a);
        case 97:  return limits(0, a, 0, b);
        case 99:  return system_info(a);
        case 102: case 104: case 107: case 108: return LINUX_UID;          /* getuid, getgid, geteuid, getegid */
        case 105: case 106: return (uint32_t)a == LINUX_UID ? 0 : -ZX_EPERM;      /* setuid, setgid */
        case 110: return syscall_native(ZX_SYS_GETPPID, 0, 0, 0);
        case 113: case 114: return same_id(a) && same_id(b) ? 0 : -ZX_EPERM;      /* setreuid, setregid */
        case 117: case 119: return same_id(a) && same_id(b) && same_id(c) ? 0 : -ZX_EPERM;      /* setresuid, setresgid */
        case 118: case 120: return three_ids(a, b, c);
        case 137: return a ? volume_info(a, 0, b) : -ZX_EFAULT;
        case 138: return volume_info(0, a, b);
        case 140: return a > 2 ? -ZX_EINVAL : 20;                        /* getpriority: 20 - nice; nice hep 0 */
        case 141: return a > 2 ? -ZX_EINVAL : (int32_t)c ? -ZX_EACCES : 0;
        case 143: { static const int32_t NONE; return b ? put(b, &NONE, 4) : -ZX_EINVAL; }        /* sched_getparam: SCHED_OTHER'ın önceliği hep 0 */
        case 145: return 0;                                              /* sched_getscheduler: SCHED_OTHER */
        case 157: return process_control(a, b);
        case 158: return arch_prctl(a, b);
        case 186: return (intptr_t)self()->pid;
        case 187: return proc_fd(self()->proc, a) == TASK_FD_FREE ? -ZX_EBADF : 0;      /* readahead: yalnızca öneri */
        case 188: case 189: case 190: case 191: case 192: case 193: case 194: case 195: case 196: case 197: case 198: case 199:
            return -ZX_EOPNOTSUPP;                                       /* ek öznitelikler (xattr): dosya sistemi tutmuyor */
        case 201: return seconds(a);
        case 202: return futex(r);
        case 204: return affinity(b, c);
        case 213: return (int32_t)a > 0 ? new_fd(ZX_FD_EPOLL, 0, 0) : -ZX_EINVAL;
        case 217: return read_dir(a, b, c);
        case 218: self()->tid_addr = syscall_user_ok(a, 4, 1) && !(a & 3) ? a : 0; return (intptr_t)self()->pid;
        case 221: return proc_fd(self()->proc, a) == TASK_FD_FREE ? -ZX_EBADF : 0;      /* fadvise64: yalnızca öneri */
        case 228: return clock_get(a, b);
        case 229: return clock_step(a, b);
        case 230: return sleep_until(a, b & 1, c, d);
        case 231: task_exit((int32_t)(a & 0xFF)); return 0;
        case 232: return epoll_wait(r, 0);
        case 233: return epoll_control(a, b, c, d);
        case 247: return waitid(a, b, c, d);
        case 257: return open_at((int32_t)a, b, (uint32_t)c, (uint32_t)d);
        case 258: return path_op((int32_t)a, b, 0, (uint32_t)c);
        case 260: return b ? change_owner((int32_t)a, b, !(r->r8 & 0x100), (uint32_t)c, (uint32_t)d) : -ZX_EFAULT;
        case 262: return stat_at((int32_t)a, b, c, (uint32_t)d);
        case 263: return c & ~(uintptr_t)0x200 ? -ZX_EINVAL : path_op((int32_t)a, b, c ? 2 : 1, 0);
        case 264: return rename_at((int32_t)a, b, (int32_t)c, d, 0);
        case 265: return link_at((int32_t)a, b, (int32_t)c, d, (uint32_t)r->r8);
        case 266: return symlink_at(a, (int32_t)b, c);
        case 267: return readlink_at((int32_t)a, b, c, d);
        case 268: return b ? change_mode((int32_t)a, b, (uint32_t)c) : -ZX_EFAULT;
        case 269: case 439: return access_at((int32_t)a, b, (uint32_t)c);
        case 270: return select_call(r, 1);
        case 271: return ppoll(r);
        case 280: return change_times((int32_t)a, b, c, (uint32_t)d);
        case 281: return epoll_wait(r, 1);
        case 284: return new_fd(ZX_FD_EVENTFD, (uint32_t)a, 0);
        case 290: return new_fd(ZX_FD_EVENTFD, (uint32_t)a, b);
        case 291: return new_fd(ZX_FD_EPOLL, 0, a);
        case 292: return dup3(a, b, c);
        case 293: return make_pipe(a, (uint32_t)b);
        case 302: return limits(a, b, c, d);
        case 316: return rename_at((int32_t)a, b, (int32_t)c, d, r->r8);
        case 318: return get_random(a, b, c);
        case 319: return memfd(a, b);
        case 332: return stat_x((int32_t)a, b, (uint32_t)c, r->r8);
        default:  return missing((uint32_t)r->rax);
    }
}

void linux_syscall(registers_t *regs) {
    syscall_enter();
    uint64_t call = regs->rax;
    intptr_t ret = self()->proc->linux_abi ? dispatch(regs) : -ZX_ENOSYS;
    self()->lookup_mark = 0;
    if (self()->proc->exiting) task_exit(-1);
    if ((call != 59 && call != 15) || ret < 0) regs->rax = (uint64_t)ret;       /* execve ve rt_sigreturn yazmaçların hepsini kurar */
    linux_signal_return(regs, call == 15 || call == 59 ? LINUX_NO_CALL : call);
}
