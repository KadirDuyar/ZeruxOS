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
#include "events.h"
#include "klog.h"
#include "linuxfs.h"
#include "random.h"
#include "rtc.h"
#include "security.h"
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

/* Programın verdiği yol -> ZeruX yolu. ".." önce çözülür: kökün üstüne çıkılamaz */
static int resolve(int32_t dir, uintptr_t upath, char out[PATH_MAX]) {
    char path[PATH_MAX];
    uint8_t first;
    int r = get(&first, upath, 1);
    if (r < 0) return r;
    if (!first) return -ZX_ENOENT;
    const char *from = "/";
    if (first != '/' && (r = folder(dir, &from)) < 0) return r;
    r = syscall_user_path(upath, from, path);
    if (r < 0) return r;
    uint32_t n = 0, i = 0;
    for (; LINUX_ROOT[n]; n++) out[n] = LINUX_ROOT[n];
    for (; path[i] && n < PATH_MAX - 1; i++) out[n++] = path[i];
    if (path[i]) return -ZX_ENAMETOOLONG;
    out[n] = '\0';
    return 0;
}

/* execve ve readlink: programın kendi dosyası (LINUX_ROOT'un dışında da olabilir) */
static int is_self(const char *path) { return same(path, LINUX_ROOT "/proc/self/exe"); }

/* Linux açılış bayrakları -> ZX_O_* */
static uint32_t open_flags(uint32_t f) {
    return (f & 3) | (f & 0x40 ? ZX_O_CREAT : 0) | (f & 0x80 ? ZX_O_EXCL : 0) | (f & 0x200 ? ZX_O_TRUNC : 0) |
           (f & 0x400 ? ZX_O_APPEND : 0) | (f & 0x800 ? ZX_O_NONBLOCK : 0) | (f & 0x80000 ? ZX_O_CLOEXEC : 0);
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

static intptr_t open_at(int32_t dir, uintptr_t upath, uint32_t flags) {
    char path[PATH_MAX];
    int r = resolve(dir, upath, path);
    if (r < 0) return r;
    if ((r = follow(path)) >= 0) {
        intptr_t fd = syscall_native(ZX_SYS_DUP, (uintptr_t)r, 0, 0);
        if (fd >= 0 && (flags & LINUX_CLOEXEC)) proc_set_cloexec(self()->proc, (uint32_t)fd, 1);
        return fd;
    }
    if (r < -1) return r + 1;
    const char *v = special(path);
    struct zx_stat z;
    if (!v && (flags & 0x10000) && syscall_stat(path, &z) == 0 && (z.st_mode & ZX_S_IFMT) != ZX_S_IFDIR) return -ZX_ENOTDIR;      /* O_DIRECTORY */
    int32_t kfd = v ? linuxfs_open(v, open_flags(flags)) : -1;
    if (v && kfd < 0) return kfd;
    intptr_t fd = v ? syscall_fd_give(kfd, open_flags(flags)) : syscall_open(path, open_flags(flags));
    if (fd < 0) return fd;
    kfd = proc_fd(self()->proc, (uintptr_t)fd);
    if (kfd >= 0) {
        if ((flags & 0x10000) && vfs_node_type(vfs_get_node(kfd)) != VFS_DIRECTORY) { syscall_native(SYS_CLOSE, (uintptr_t)fd, 0, 0); return -ZX_ENOTDIR; }
        vfs_fd_set_path(kfd, path);              /* yer yoksa: klasöre göre yol ENOTDIR alır, /proc/self/fd adı göstermez */
    }
    return fd;
}

static intptr_t path_op(int32_t dir, uintptr_t upath, int which) {
    char path[PATH_MAX];
    int r = resolve(dir, upath, path);
    if (r < 0) return r;
    const char *v = special(path);
    if (v) return which == 1 ? linuxfs_unlink(v) : -ZX_EPERM;
    if (which == 1 && sec_check_path(path, 1) == 0 && (r = unix_unlink(visible(path))) != -ZX_ENOENT) return r;      /* yerel soketin adı */
    return syscall_path_op(path, which);
}

static intptr_t rename_at(int32_t dir, uintptr_t ufrom, int32_t dir2, uintptr_t uto, uintptr_t flags) {
    char from[PATH_MAX], to[PATH_MAX];
    if (flags) return -ZX_EINVAL;                /* NOREPLACE, EXCHANGE: yok */
    int r = resolve(dir, ufrom, from);
    if (r == 0) r = resolve(dir2, uto, to);
    return r < 0 ? r : syscall_rename(from, to);
}

static intptr_t change_dir(uintptr_t upath) {
    char path[PATH_MAX];
    int r = resolve(AT_FDCWD, upath, path);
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

static int put_stat(uintptr_t to, const struct zx_stat *z, uint32_t rdev) {
    stat_t s = { .dev = 1, .rdev = rdev, .ino = z->st_ino, .nlink = z->st_nlink, .mode = z->st_mode, .uid = LINUX_UID, .gid = LINUX_UID,
                 .size = z->st_size, .blksize = 4096, .blocks = ((uint64_t)z->st_size + 511) / 512 };
    return put(to, &s, sizeof(s));
}

static intptr_t stat_fd(uintptr_t fd, uintptr_t to) {
    struct zx_stat z;
    uint32_t uid, rdev = 0;
    int32_t kfd = proc_fd(self()->proc, fd);
    int r = kfd >= 0 && linuxfs_stat(vfs_get_node(kfd), &z, &uid, &rdev) == 0 ? 0 : syscall_fstat(fd, &z);
    if (r == 0 && linux_is_socket(fd)) z.st_mode = 0140777;
    return r < 0 ? r : put_stat(to, &z, rdev);
}

/* link: son bağ izlenmez (lstat). 0 | -errno */
static int stat_path(char path[PATH_MAX], int link, struct zx_stat *z, uint32_t *rdev) {
    char to[PATH_MAX];
    *rdev = 0;
    const char *v = special(path);
    if (v && link && linuxfs_readlink(v, to) >= 0) {
        *z = (struct zx_stat){ .st_ino = 1, .st_mode = 0120777, .st_nlink = 1 };
        return 0;
    }
    int n = follow(path);
    if (n < -1) return n + 1;
    if (n >= 0) return syscall_fstat((uintptr_t)n, z);
    if (!(v = special(path))) return syscall_stat(path, z);
    vfs_node_t *node = linuxfs_lookup(v);
    if (!node) return vfs_lookup_error();
    uint32_t uid;
    n = linuxfs_stat(node, z, &uid, rdev);
    linuxfs_release(node);
    return n < 0 ? -ZX_ENOENT : 0;
}

static intptr_t stat_at(int32_t dir, uintptr_t upath, uintptr_t to, uint32_t flags) {
    uint8_t first;
    if ((flags & AT_EMPTY) && get(&first, upath, 1) == 0 && !first) return stat_fd((uintptr_t)dir, to);
    char path[PATH_MAX];
    struct zx_stat z;
    uint32_t rdev = 0;
    int r = resolve(dir, upath, path);
    if (r == 0) r = stat_path(path, (flags & 0x100) != 0, &z, &rdev);
    return r < 0 ? r : put_stat(to, &z, rdev);
}

static intptr_t access_at(int32_t dir, uintptr_t upath) {
    char path[PATH_MAX];
    struct zx_stat z;
    int r = resolve(dir, upath, path);
    uint32_t rdev;
    return r < 0 ? r : stat_path(path, 0, &z, &rdev);
}

static intptr_t readlink_at(int32_t dir, uintptr_t upath, uintptr_t to, uintptr_t size) {
    char path[PATH_MAX];
    int r = resolve(dir, upath, path);
    if (r < 0) return r;
    char target[PATH_MAX];
    const char *app = self()->proc->app, *v = visible(app), *in = special(path);
    if (!v) v = app;
    if (in && !is_self(path)) {
        if ((r = linuxfs_readlink(in, target)) < 0) return r;
        v = target;
    } else if (!in) {
        struct zx_stat z;
        r = syscall_stat(path, &z);
        return r < 0 ? r : -ZX_EINVAL;           /* var ama bağ değil */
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
static intptr_t fcntl(uintptr_t fd, uintptr_t cmd, uintptr_t arg) {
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

/* 1970'ten beri ns. Saat yongası bir kez okunur, sonrası işlemci sayacından: geri gitmez */
static uint64_t unix_ns(void) {
    static uint64_t s_base;
    if (!s_base) {
        rtc_time_t t;
        rtc_read_time(&t);
        uint32_t y = t.month <= 2 ? t.year - 1u : t.year, era = y / 400, yoe = y - era * 400;
        uint32_t doy = (153u * (t.month + (t.month > 2 ? -3u : 9u)) + 2) / 5 + t.day - 1;
        uint64_t days = (uint64_t)era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        s_base = (days * 86400 + t.hour * 3600u + t.minute * 60u + t.second) * NS - timer_get_ns();
    }
    return s_base + timer_get_ns();
}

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

static intptr_t time_of_day(uintptr_t to) {
    uint64_t ns = unix_ns(), tv[2] = { ns / NS, ns % NS / 1000 };
    return to ? put(to, tv, sizeof(tv)) : 0;
}

/* absolute: verilen an gelene dek. Sinyal keserse göreli uykunun kalanı left'e yazılır */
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
    uint64_t tls = self()->tls;
    if (op == 0x1002) return syscall_native(ZX_SYS_THREAD, ZX_THREAD_TLS, addr, 0);     /* ARCH_SET_FS */
    if (op == 0x1003) return put(addr, &tls, sizeof(tls));                              /* ARCH_GET_FS */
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
    int e = resolve(AT_FDCWD, r->rdi, path);
    if (e < 0) return e;
    return syscall_execve(r, is_self(path) ? self()->proc->app : path, r->rsi, r->rdx);
}

/* Çıkış kodu eksi olan program sinyalle bitmiştir (linux.h). Kaynak kullanımı ölçülmüyor: sıfır */
static intptr_t wait4(intptr_t pid, uintptr_t status, uintptr_t options, uintptr_t usage) {
    static const uint8_t ZERO[144];
    if (options & ~(uintptr_t)0xE000000Bu) return -ZX_EINVAL;
    if (pid < -1) return -ZX_ECHILD;                      /* işlem grupları yok */
    if ((status && !syscall_user_ok(status, 4, 1)) || (usage && !syscall_user_ok(usage, sizeof(ZERO), 1))) return -ZX_EFAULT;
    int32_t code = 0, got = task_wait(pid ? (int32_t)pid : -1, &code, options & 1);
    if (got < 0) return got == -ZX_EINTR ? got : -ZX_ECHILD;
    code = code < 0 ? -code & 0x7F : (code & 0xFF) << 8;
    if (got && status) put(status, &code, sizeof(code));
    if (got && usage) put(usage, ZERO, sizeof(ZERO));
    return got;
}

static intptr_t waitid(uintptr_t type, uintptr_t id, uintptr_t to, uintptr_t options) {
    if (type > 1 || !(options & 4) || (options & ~(uintptr_t)0xE000000Fu)) return -ZX_EINVAL;      /* P_ALL, P_PID; WEXITED */
    if (to && !syscall_user_ok(to, 128, 1)) return -ZX_EFAULT;
    int32_t code = 0, got = task_wait(type ? (int32_t)id : -1, &code, options & 1);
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

/* ioctl: FIONREAD, FIONBIO, FIOCLEX, FIONCLEX. Uçbirim yok */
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
        default: return -ENOTTY;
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
        case 2:   return open_at(AT_FDCWD, a, (uint32_t)b);
        case 3:   return syscall_native(SYS_CLOSE, a, 0, 0);
        case 4:   return stat_at(AT_FDCWD, a, b, 0);
        case 6:   return stat_at(AT_FDCWD, a, b, 0x100);
        case 5:   return stat_fd(a, b);
        case 7:   return syscall_native(ZX_SYS_POLL, a, b, (uintptr_t)(intptr_t)(int32_t)c);
        case 8:   return seek(a, (intptr_t)b, c);
        case 9:   return map(r);
        case 10:  return protect(a, b, c);
        case 11:  return borrowed() ? -ZX_ENOMEM : syscall_native(ZX_SYS_MUNMAP, a, b, 0);
        case 12:  return borrowed() ? (intptr_t)self()->proc->heap_end : syscall_brk(a);
        case 13: case 14: case 15: case 34: case 62: case 127: case 128: case 130: case 131: case 200: case 234:
            return linux_signal_call((uint32_t)r->rax, r);
        case 16:  return io_control(a, (uint32_t)b, c);
        case 17:  return rw_at(a, b, c, d, 0);
        case 18:  return wrote(rw_at(a, b, c, d, 1));
        case 19:  return linux_is_socket(a) ? linux_socket_rw(a, b, c, 0) : rw_vector(SYS_READ, a, b, c);
        case 20:  return linux_is_socket(a) ? linux_socket_rw(a, b, c, 1) : wrote(rw_vector(SYS_WRITE, a, b, c));
        case 21:  return access_at(AT_FDCWD, a);
        case 22:  return make_pipe(a, 0);
        case 23:  return select_call(r, 0);
        case 24:  return syscall_native(SYS_YIELD, 0, 0, 0);
        case 28:  return borrowed() ? -ZX_ENOMEM : syscall_native(ZX_SYS_MADVISE, a, b, c);
        case 32:  return syscall_native(ZX_SYS_DUP, a, 0, 0);
        case 33:  return syscall_native(ZX_SYS_DUP2, a, b, 0);
        case 35:  return sleep_until(1, 0, a, b);
        case 39:  return (intptr_t)self()->proc->pid;
        case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55:
        case 288: case 307:
            return linux_socket_call((uint32_t)r->rax, r);
        case 56:  return clone(r, (uint32_t)a, b, c, d, r->r8);
        case 57:  return clone(r, 0, 0, 0, 0, 0);
        case 58:  return clone(r, CLONE_VM | CLONE_VFORK, 0, 0, 0, 0);
        case 59:  return execve(r);
        case 60:  if (self()->proc->threads > 1) task_exit_thread(); task_exit((int32_t)(a & 0xFF)); return 0;
        case 61:  return wait4((int32_t)a, b, c, d);
        case 63:  return uname(a);
        case 72:  return fcntl(a, b, c);
        case 74: case 75: return sync_fd(a);
        case 77:  return syscall_native(ZX_SYS_FTRUNCATE, a, b, 0);
        case 79:  return get_cwd(a, b);
        case 80:  return change_dir(a);
        case 81:  return change_dir_fd(a);
        case 82:  return rename_at(AT_FDCWD, a, AT_FDCWD, b, 0);
        case 83:  return path_op(AT_FDCWD, a, 0);
        case 84:  return path_op(AT_FDCWD, a, 2);
        case 85:  return open_at(AT_FDCWD, a, 0x241);
        case 87:  return path_op(AT_FDCWD, a, 1);
        case 89:  return readlink_at(AT_FDCWD, a, b, c);
        case 96:  return time_of_day(a);
        case 97:  return limits(0, a, 0, b);
        case 102: case 104: case 107: case 108: return LINUX_UID;          /* getuid, getgid, geteuid, getegid */
        case 110: return syscall_native(ZX_SYS_GETPPID, 0, 0, 0);
        case 118: case 120: return three_ids(a, b, c);
        case 157: return process_control(a, b);
        case 158: return arch_prctl(a, b);
        case 186: return (intptr_t)self()->pid;
        case 202: return futex(r);
        case 204: return affinity(b, c);
        case 213: return (int32_t)a > 0 ? new_fd(ZX_FD_EPOLL, 0, 0) : -ZX_EINVAL;
        case 217: return read_dir(a, b, c);
        case 218: self()->tid_addr = syscall_user_ok(a, 4, 1) && !(a & 3) ? a : 0; return (intptr_t)self()->pid;
        case 228: return clock_get(a, b);
        case 230: return sleep_until(a, b & 1, c, d);
        case 231: task_exit((int32_t)(a & 0xFF)); return 0;
        case 232: return epoll_wait(r, 0);
        case 233: return epoll_control(a, b, c, d);
        case 247: return waitid(a, b, c, d);
        case 257: return open_at((int32_t)a, b, (uint32_t)c);
        case 258: return path_op((int32_t)a, b, 0);
        case 262: return stat_at((int32_t)a, b, c, (uint32_t)d);
        case 263: return c & ~(uintptr_t)0x200 ? -ZX_EINVAL : path_op((int32_t)a, b, c ? 2 : 1);
        case 264: return rename_at((int32_t)a, b, (int32_t)c, d, 0);
        case 267: return readlink_at((int32_t)a, b, c, d);
        case 269: case 439: return access_at((int32_t)a, b);
        case 270: return select_call(r, 1);
        case 271: return ppoll(r);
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
        default:  return missing((uint32_t)r->rax);
    }
}

void linux_syscall(registers_t *regs) {
    syscall_enter();
    uint64_t call = regs->rax;
    intptr_t ret = self()->proc->linux_abi ? dispatch(regs) : -ZX_ENOSYS;
    if (self()->proc->exiting) task_exit(-1);
    if ((call != 59 && call != 15) || ret < 0) regs->rax = (uint64_t)ret;       /* execve ve rt_sigreturn yazmaçların hepsini kurar */
    linux_signal_return(regs, call == 15 || call == 59 ? LINUX_NO_CALL : call);
}
