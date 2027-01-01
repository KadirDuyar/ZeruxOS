/* =============================================================================
 * ZeruX OS — Linux programlarının /proc ve /dev'i: testler
 * File: kernel/tests/selftest_linuxfs.c
 * =============================================================================
 */
#include "linuxfs.h"
#include "cpu.h"
#include "elf.h"
#include "kheap.h"
#include "libc.h"
#include "net.h"
#include "pipe.h"
#include "pmm.h"
#include "serial.h"
#include "shm.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include <stdbool.h>

typedef bool (*chk_t)(bool cond, const char *what);

#define BIG 65536u
static char *g_buf;                  /* iki yarım: her biri BIG */

static const char *find(const char *text, const char *word) {
    size_t n = kstrlen(word);
    for (; text && *text; text++) if (!kstrncmp(text, word, n)) return text;
    return NULL;
}

/* Dosyayı part baytlık okumalarla buf'a alır. Uzunluk | -errno */
static int32_t slurp(const char *path, char *buf, uint32_t part) {
    int32_t fd = linuxfs_open(path, ZX_O_RDONLY), n, len = 0;
    if (fd < 0) return fd;
    while ((uint32_t)len + part < BIG && (n = vfs_read(fd, buf + len, part)) > 0) len += n;
    buf[len] = '\0';
    vfs_close(fd);
    return len;
}

/* Aynı açık dosya önce parça parça, sonra tek okumada: bayt bayt aynı mı, son satır tam mı */
static bool same_twice(const char *path) {
    int32_t fd = linuxfs_open(path, ZX_O_RDONLY), n, len = 0;
    char *a = g_buf, *b = g_buf + BIG;
    if (fd < 0) return false;
    while (len < (int32_t)BIG - 8 && (n = vfs_read(fd, a + len, 7)) > 0) len += n;
    n = vfs_pread(fd, b, BIG, 0);
    bool ok = n == len && vfs_pread(fd, b, 1, (uint32_t)len) == 0 && vfs_pread(fd, b + 1, 1, 0xFFFFFFF0u) == 0;
    vfs_pread(fd, b, BIG, 0);
    for (int32_t i = 0; i < len; i++) ok = ok && a[i] == b[i];
    if (len && a[len - 1] != '\n') ok = false;
    vfs_close(fd);
    return ok;
}

static int fails_with(const char *path, int err) {
    vfs_node_t *n = linuxfs_lookup(path);
    if (n) linuxfs_release(n);
    return !n && vfs_lookup_error() == err && linuxfs_open(path, ZX_O_RDONLY) == err;
}

static bool opens(const char *path, uint32_t flags) {
    int32_t fd = linuxfs_open(path, flags);
    if (fd >= 0) vfs_close(fd);
    return fd >= 0;
}

static bool links_to(const char *path, const char *want) {
    char to[ZX_PATH_MAX];
    int n = linuxfs_readlink(path, to);
    if (n == (int)kstrlen(want) && !kstrcmp(to, want)) return true;
    serial_printf("       %s -> %s (%d), beklenen %s\n", path, n < 0 ? "-" : to, n, want);
    return false;
}

/* Dizindeki bütün adlar; word varsa orada mı. Sayısı | -1 */
static int list(const char *path, const char *word, bool *found) {
    int32_t fd = linuxfs_open(path, ZX_O_RDONLY);
    struct dirent *e;
    int n = 0;
    *found = false;
    if (fd < 0) return -1;
    for (; (e = vfs_readdir(fd, (uint32_t)n)); n++) if (e->ino && !kstrcmp(e->name, word)) *found = true;
    vfs_close(fd);
    return n;
}

/* Ağaçtaki her dosya: okunur, yazılamaz, düğümü stat verir. Hata sayısı */
static int walk(const char *path, int depth, int *files) {
    int32_t fd = linuxfs_open(path, ZX_O_RDONLY);
    struct dirent *e;
    int bad = fd < 0;
    for (uint32_t i = 0; fd >= 0 && (e = vfs_readdir(fd, i)); i++) {
        char sub[ZX_PATH_MAX], to[ZX_PATH_MAX];
        struct zx_stat st;
        uint32_t uid, rdev;
        ksprintf(sub, "%s/%s", path, e->name);
        if (linuxfs_readlink(sub, to) != -ZX_EINVAL) continue;      /* bağ ya da yolu bilinmeyen dosya */
        vfs_node_t *n = linuxfs_lookup(sub);
        bool ok = n && linuxfs_stat(n, &st, &uid, &rdev) == 0 && st.st_ino == e->ino;
        if (n) linuxfs_release(n);
        if (ok && (st.st_mode & ZX_S_IFMT) == ZX_S_IFDIR) bad += depth > 5 || walk(sub, depth + 1, files);
        else if (ok && (st.st_mode & ZX_S_IFMT) == ZX_S_IFREG) {
            ok = same_twice(sub) && linuxfs_open(sub, ZX_O_WRONLY) == -ZX_EACCES && linuxfs_open(sub, ZX_O_RDWR | ZX_O_TRUNC) == -ZX_EACCES;
            ++*files;
        }
        if (!ok) { serial_printf("       %s\n", sub); bad++; }
    }
    if (fd >= 0) vfs_close(fd);
    return bad;
}

static uint32_t number(const char **p) {
    uint32_t v = 0;
    while (**p == ' ' || **p == '\t') ++*p;
    while (**p >= '0' && **p <= '9') v = v * 10 + (uint32_t)(*(*p)++ - '0');
    return v;
}

static uint32_t field(const char *text, const char *name) {
    const char *p = find(text, name);
    if (!p) return 0xFFFFFFFFu;
    p += kstrlen(name);
    return number(&p);
}

static bool hex(const char **p, uintptr_t *v) {
    const char *from = *p;
    for (*v = 0; ; ++*p) {
        char c = **p;
        if (c >= '0' && c <= '9') *v = *v << 4 | (uintptr_t)(c - '0');
        else if (c >= 'a' && c <= 'f') *v = *v << 4 | (uintptr_t)(c - 'a' + 10);
        else return *p - from >= 8;
    }
}

/* Satırlar sıralı ve ayrık, adresler program alanında; toplam sayfa *pages'e */
static bool maps_ok(const char *p, uint32_t *pages) {
    uintptr_t last = 0, a, b;
    *pages = 0;
    if (!*p) return false;
    while (*p) {
        if (!hex(&p, &a) || *p++ != '-' || !hex(&p, &b) || *p++ != ' ') return false;
        if (a < last || b <= a || a < VMM_USER_BASE || b > VMM_MMAP_END || ((a | b) & 0xFFF)) return false;
        if ((p[0] != 'r' && p[0] != '-') || (p[1] != 'w' && p[1] != '-') || (p[2] != 'x' && p[2] != '-') || (p[3] != 'p' && p[3] != 's')) return false;
        if (kstrncmp(p + 4, " 00000000 00:00 0", 17)) return false;
        last = b;
        *pages += (uint32_t)((b - a) / VMM_PAGE_SIZE);
        while (*p && *p++ != '\n') { }
    }
    return true;
}

static void wait_end(int pid) {
    int32_t st;
    task_kill(pid);
    for (int i = 0; i < 300 && task_wait(pid, &st, 1) != pid; i++) task_sleep_ms(10);
}

static void test_process(chk_t check, void (*act)(const char *)) {
    static const char *const av[] = { "cat", "/wire/random", NULL };      /* boru dolunca yazmada bekler */
    process_t *self = task_get_current()->proc;
    char path[64], *text = g_buf;
    int32_t r, w;
    bool found;
    if (!check(pipe_create(&r, &w) == 0, "boru")) return;
    self->fds[1] = w;
    int pid = elf_spawn("/disk/fat0/bin/cat.elf", av, NULL, 0);
    self->fds[1] = TASK_FD_FREE;
    if (!check(pid > 0, "deneme programi basladi")) { vfs_close(r); vfs_close(w); return; }
    task_sleep_ms(300);

    ksprintf(path, "/proc/%d/maps", pid);
    uint32_t pages = 0, size;
    int32_t n = slurp(path, text, 4096);
    check(n > 0 && maps_ok(text, &pages) && find(text, "[stack]") && find(text, " r-xp "), "maps: adresler sirali, program alaninda, yigin ve kod gorunuyor");

    ksprintf(path, "/proc/%d/statm", pid);
    slurp(path, text, 4096);
    const char *p = text;
    size = number(&p);
    uint32_t rss = number(&p);
    check(size == pages && rss > 0 && rss <= size, "statm: maps ile ayni boy");

    ksprintf(path, "/proc/%d/stat", pid);
    slurp(path, text, 4096);
    int spaces = 0;
    for (p = text; *p; p++) spaces += *p == ' ';
    ksprintf(path, "%d (cat.elf) ", pid);
    check(!kstrncmp(text, path, kstrlen(path)) && spaces == 51, "stat: 52 alan, numara ve ad");

    ksprintf(path, "/proc/%d/status", pid);
    slurp(path, text, 4096);
    check(find(text, "Name:\tcat.elf\n") == text && field(text, "\nPid:") == (uint32_t)pid && field(text, "\nThreads:") == 1 &&
          field(text, "\nUid:") == LINUXFS_UID && field(text, "VmSize:") == size * 4 && find(text, "CapEff:\t0000000000000000\n"), "status alanlari");

    ksprintf(path, "/proc/%d/task/%d/comm", pid, pid);
    slurp(path, text, 4096);
    check(!kstrcmp(text, "cat.elf\n"), "task/<tid>/comm");
    ksprintf(path, "/proc/%d/fd", pid);
    check(list(path, "1", &found) == 2 && found, "fd: programin iki acik dosyasi");
    ksprintf(path, "/proc/%d/fd/1", pid);
    char pipe[ZX_PATH_MAX] = "";
    linuxfs_readlink(path, pipe);
    check(!kstrncmp(pipe, "pipe:[", 6) && pipe[6] != '0' && linuxfs_fd(path) == -1, "fd/1 bir boru; baskasinin dosyasi dup edilemez");
    ksprintf(path, "/proc/%d/exe", pid);
    check(links_to(path, "/disk/fat0/bin/cat.elf"), "exe");

    /* Başka kullanıcı: ne aramada ne listede */
    char num[16];
    ksprintf(num, "%d", pid);
    ksprintf(path, "/proc/%d", pid);
    act("t-veli");
    bool hidden = fails_with(path, -ZX_ENOENT) && list("/proc", num, &found) > 0 && !found;
    act("t-ali");
    check(hidden && list("/proc", num, &found) > 0 && found, "baska kullanicinin islemi gorunmez");
    check(fails_with("/proc/1", -ZX_ENOENT) && fails_with("/proc/0", -ZX_ENOENT), "kernel thread'leri gorunmez");

    /* İşlem dosyaları açıkken biter */
    int32_t fd[3];
    vfs_node_t *dir = linuxfs_lookup(path);
    for (int i = 0; i < 3; i++) {
        ksprintf(path, i == 0 ? "/proc/%d/maps" : i == 1 ? "/proc/%d/fd" : "/proc/%d/task", pid);
        fd[i] = linuxfs_open(path, ZX_O_RDONLY);
    }
    wait_end(pid);
    n = vfs_read(fd[0], text, BIG);
    text[n > 0 ? n : 0] = '\0';
    check(maps_ok(text, &pages), "islem bitti: acik maps okunabiliyor");
    vfs_node_t *sub = dir ? dir->ops->finddir(dir, "stat") : NULL;
    check(!vfs_readdir(fd[1], 0) && !vfs_readdir(fd[2], 0) && dir && !dir->ops->readdir(dir, 0) && !sub, "islem bitti: dizinleri bos");
    for (int i = 0; i < 3; i++) vfs_close(fd[i]);
    if (dir) linuxfs_release(dir);
    vfs_close(r);
    vfs_close(w);
}

static void test_global(chk_t check) {
    char *t = g_buf;
    slurp("/proc/meminfo", t, 4096);
    uint32_t total = field(t, "MemTotal:"), left = field(t, "\nMemFree:");
    check(total == pmm_get_total_blocks() * 4 && left > 0 && left < total && field(t, "\nMemAvailable:") <= left && field(t, "\nSwapTotal:") == 0, "meminfo kernel'in sayilari");
    slurp("/proc/cpuinfo", t, 4096);
    int cpus = 0;
    for (const char *p = t; (p = find(p, "processor\t: ")); p++) cpus++;
    check(cpus == smp_cpu_online() && find(t, "\nflags\t\t: fpu ") && find(t, " tsc ") && find(t, "\n\n") && !find(t, " avx"), "cpuinfo: cekirdekler ve bayraklar");
    slurp("/proc/stat", t, 4096);
    uint32_t boot = field(t, "\nbtime ");
    cpus = 0;
    for (const char *p = t; (p = find(p, "\ncpu")); p++) cpus++;
    check(!kstrncmp(t, "cpu  0 ", 7) && cpus == smp_cpu_online() && boot > 1700000000u && boot < 0xFFFFFFFFu, "stat: cekirdek satirlari ve acilis ani");
    slurp("/proc/uptime", t, 4096);
    const char *p = t;
    uint32_t sec = number(&p), now = timer_get_ticks() / KERNEL_HERTZ;
    check(*p == '.' && p[3] == ' ' && now - sec <= 1, "uptime");
    slurp("/proc/version", t, 4096);
    bool ok = !kstrncmp(t, "Linux version " LINUXFS_RELEASE " ", sizeof("Linux version " LINUXFS_RELEASE));
    slurp("/proc/sys/kernel/osrelease", t, 4096);
    check(ok && !kstrcmp(t, LINUXFS_RELEASE "\n"), "version ve osrelease ayni surum");
    slurp("/proc/self/mountinfo", t, 4096);
    check(find(t, " /dev/shm rw - tmpfs ") && find(t, " /proc ro - proc "), "mountinfo");
}

static void test_paths(chk_t check) {
    char num[16], longer[ZX_PATH_MAX + 40], to[ZX_PATH_MAX];
    check(fails_with("/proc/yok", -ZX_ENOENT) && fails_with("/dev/yok", -ZX_ENOENT) && fails_with("/proc/self/yok", -ZX_ENOENT) &&
          fails_with("/proc/sys/vm/yok", -ZX_ENOENT) && fails_with("/dev/shm/yok", -ZX_ENOENT) && fails_with("/proc/self/fd/900", -ZX_ENOENT), "olmayan yollar ENOENT");
    check(fails_with("/proc/4294967295", -ZX_ENOENT) && fails_with("/proc/4294967296", -ZX_ENOENT) && fails_with("/proc/99999999999999999999999", -ZX_ENOENT) &&
          fails_with("/proc/-1", -ZX_ENOENT) && fails_with("/proc/01", -ZX_ENOENT) && fails_with("/proc/self/task/4294967297", -ZX_ENOENT), "asiri buyuk ve bozuk numaralar");
    check(fails_with("/proc/self/../..", -ZX_ENOENT) && fails_with("/", -ZX_ENOENT) && fails_with("proc/self", -ZX_ENOENT) && fails_with("/process", -ZX_ENOENT) &&
          fails_with("/proc/../etc/passwd", -ZX_ENOENT) && fails_with("/proc/version/x", -ZX_ENOTDIR) && fails_with("/dev/null/x", -ZX_ENOTDIR), "disari cikan ve dosyanin altina inen yollar");
    for (uint32_t i = 0; i < sizeof(longer) - 1; i++) longer[i] = i % 2 ? 'a' : '/';
    longer[sizeof(longer) - 1] = '\0';
    kmemcpy(longer, "/proc/", 6);
    check(fails_with(longer, -ZX_ENAMETOOLONG) && !linuxfs_lookup(NULL) && !linuxfs_lookup(""), "cok uzun ve bos yol");
    check(opens("//proc/./self/../self//stat", 0) && opens("/proc/../dev/null", 0) && opens("/dev/fd", 0) && opens("/proc/self/", 0), "sadelesen yollar");
    check(linuxfs_owns("/proc") && linuxfs_owns("/dev/shm/x") && linuxfs_owns("/a/../proc/x") && !linuxfs_owns("/proc/..") && !linuxfs_owns("/device") && !linuxfs_owns("dev"), "hangi yollar bu modulun");

    ksprintf(num, "%d", (int)task_get_current()->pid);
    check(links_to("/proc/self", num) && links_to("/dev/fd", "/proc/self/fd") && links_to("/dev/stdin", "/proc/self/fd/0") && links_to("/proc/self/cwd", "/"), "baglarin hedefleri");
    check(linuxfs_readlink("/proc/version", to) == -ZX_EINVAL && linuxfs_readlink("/proc/yok", to) == -ZX_ENOENT && linuxfs_readlink("/dev", to) == -ZX_EINVAL, "bag olmayan yol");
    check(fails_with("/dev/stdin", -ZX_ENOENT) || fails_with("/dev/stdin", -ZX_ELOOP), "bag acilmaz");
    check(linuxfs_open("/proc", ZX_O_RDWR) == -ZX_EISDIR && linuxfs_open("/proc/yeni", ZX_O_RDWR | ZX_O_CREAT) == -ZX_ENOENT &&
          linuxfs_open("/dev/yeni", ZX_O_RDWR | ZX_O_CREAT) == -ZX_ENOENT && linuxfs_unlink("/proc/version") == -ZX_EPERM && linuxfs_unlink("/dev/null") == -ZX_EPERM, "yalnizca /dev/shm'e dosya eklenir");
}

/* Açık dosyanın bağı: kendi düğümü, boru, memfd */
static void test_fds(chk_t check) {
    process_t *self = task_get_current()->proc;
    self->fds[3] = linuxfs_open("/proc/self/task", 0);
    self->fds[4] = linuxfs_open("/dev/urandom", ZX_O_RDWR);
    self->fds[5] = shm_create();
    self->fds[6] = vfs_open("/disk/fat0/bin/cat.elf", 0);
    char want[32], to[ZX_PATH_MAX];
    ksprintf(want, "/proc/%d/task", (int)self->pid);
    check(links_to("/proc/self/fd/3", want) && links_to("/dev/fd/4", "/dev/urandom") && links_to("/proc/self/fd/5", "/memfd: (deleted)"), "acik dosyanin yolu");
    check(linuxfs_readlink("/proc/self/fd/6", to) == -ZX_ENOENT, "diskteki dosyanin yolu bilinmiyor: uydurulmaz");
    check(linuxfs_fd("/dev/fd/4") == 4 && linuxfs_fd("/proc/self/fd/5") == 5 && linuxfs_fd("/dev/stdin") == -1 && linuxfs_fd("/dev/null") == -1, "yol -> fd numarasi");

    /* Gezerken kapatan program hiçbirini atlamaz */
    int32_t dir = linuxfs_open("/proc/self/fd", 0);
    struct dirent *e;
    int seen = 0;
    for (uint32_t i = 0; (e = vfs_readdir(dir, i)); i++) {
        int fd = katoi(e->name);
        if (fd < 3 || fd > 6) continue;
        vfs_close(self->fds[fd]);
        self->fds[fd] = TASK_FD_FREE;
        seen++;
    }
    vfs_close(dir);
    check(seen == 4, "fd listesi gezilirken kapatilabilir");
}

static void test_devices(chk_t check) {
    uint8_t a[64], b[64];
    int32_t null = linuxfs_open("/dev/null", ZX_O_RDWR), zero = linuxfs_open("/dev/zero", ZX_O_RDWR), full = linuxfs_open("/dev/full", ZX_O_RDWR),
            rnd = linuxfs_open("/dev/urandom", 0);
    kmemset(a, 1, sizeof(a));
    check(vfs_read(null, a, 64) == 0 && vfs_write(null, a, 64) == 64, "null");
    bool clean = vfs_read(zero, a, 64) == 64;
    for (int i = 0; i < 64; i++) clean = clean && !a[i];
    check(clean && vfs_write(zero, a, 64) == 64, "zero");
    check(vfs_read(full, a, 64) == 64 && vfs_write(full, a, 1) == -ZX_ENOSPC, "full: yer yok");
    bool differ = vfs_read(rnd, a, 64) == 64 && vfs_read(rnd, b, 64) == 64;
    int same = 0;
    for (int i = 0; i < 64; i++) same += a[i] == b[i];
    vfs_node_t *n = vfs_get_node(rnd);
    check(differ && same < 16 && n->ops->poll(n, POLLIN | POLLOUT) == (POLLIN | POLLOUT), "urandom");
    vfs_close(null); vfs_close(zero); vfs_close(full); vfs_close(rnd);

    struct zx_stat st;
    uint32_t uid, rdev;
    n = linuxfs_lookup("/dev/tty");
    bool ok = n && linuxfs_stat(n, &st, &uid, &rdev) == 0 && st.st_mode == (ZX_S_IFCHR | 0666) && rdev == 0x500;
    if (n) linuxfs_release(n);
    check(ok && linuxfs_open("/dev/tty", ZX_O_RDWR) == -ZX_ENXIO, "tty: var ama terminal yok");
}

static void test_shm(chk_t check, void (*act)(const char *)) {
    const uint32_t rw = ZX_O_RDWR | ZX_O_CREAT;
    char word[8] = { 0 };
    struct zx_stat st;
    uint32_t uid, rdev;
    bool found;
    int32_t a = linuxfs_open("/dev/shm/bir", rw | ZX_O_EXCL), b = linuxfs_open("/dev/shm/bir", ZX_O_RDWR);
    check(a >= 0 && b >= 0 && vfs_write(a, "selam", 5) == 5 && vfs_read(b, word, 8) == 5 && !kstrcmp(word, "selam"), "shm: iki acilis ayni dosya");
    check(linuxfs_open("/dev/shm/bir", rw | ZX_O_EXCL) == -ZX_EEXIST && fails_with("/dev/shm/bir/iki", -ZX_ENOTDIR) && linuxfs_open("/dev/shm/alt/iki", rw) == -ZX_ENOENT, "shm: EXCL ve alt klasor");
    check(linuxfs_stat(vfs_get_node(a), &st, &uid, &rdev) == 0 && st.st_size == 5 && uid == LINUXFS_UID && st.st_mode == (ZX_S_IFREG | 0600), "shm: stat");
    check(list("/dev/shm", "bir", &found) == 1 && found, "shm: liste");
    act("t-veli");
    bool hidden = list("/dev/shm", "bir", &found) == 0 && fails_with("/dev/shm/bir", -ZX_ENOENT) && linuxfs_unlink("/dev/shm/bir") == -ZX_ENOENT;
    act("t-ali");
    check(hidden, "shm: baska kullanicinin dosyasi gorunmez");

    task_get_current()->proc->fds[7] = a;
    bool path = links_to("/proc/self/fd/7", "/dev/shm/bir");
    check(linuxfs_unlink("/dev/shm/bir") == 0 && fails_with("/dev/shm/bir", -ZX_ENOENT) && linuxfs_unlink("/dev/shm/bir") == -ZX_ENOENT, "shm: silindi");
    check(path && links_to("/proc/self/fd/7", "/dev/shm/bir (deleted)"), "shm: acik dosyanin yolu");
    task_get_current()->proc->fds[7] = TASK_FD_FREE;
    int32_t c = linuxfs_open("/dev/shm/bir", rw);
    check(vfs_pread(a, word, 5, 0) == 5 && word[0] == 's' && vfs_read(c, word, 5) == 0, "shm: silinen dosya acik kaldikca yasar, ayni adla yenisi bos");
    vfs_close(a);
    check(vfs_pread(b, word, 5, 0) == 5 && word[4] == 'm', "shm: otekinin kapanmasi icerigi silmez");
    vfs_close(b);
    check(vfs_write(c, "x", 1) == 1 && opens("/dev/shm/bir", ZX_O_RDWR | ZX_O_TRUNC) && vfs_get_node(c)->length == 0, "shm: TRUNC");
    check(vfs_truncate(c, ZX_SHM_MAX) == 0 && vfs_truncate(c, ZX_SHM_MAX + 1u) == -ZX_EINVAL && vfs_pwrite(c, "x", 1, ZX_SHM_MAX) == -ZX_ENOSPC, "shm: boy siniri");
    vfs_truncate(c, 0);

    /* Pay sayfadır ve kullanıcının bütün dosyalarında ortaktır */
    g_linuxfs_shm_pages = 4;
    linuxfs_unlink("/dev/shm/bir");
    vfs_close(c);
    a = linuxfs_open("/dev/shm/a", rw);
    b = linuxfs_open("/dev/shm/b", rw);
    char *page = g_buf;
    check(vfs_write(a, page, 3 * 4096) == 3 * 4096 && vfs_write(b, page, 3 * 4096) == 4096 && vfs_write(b, page, 1) == -ZX_ENOSPC, "shm: kullanici payi dolunca yer yok");
    act("t-veli");
    c = linuxfs_open("/dev/shm/a", rw);
    bool other = vfs_write(c, page, 4096) == 4096 && linuxfs_unlink("/dev/shm/a") == 0;
    vfs_close(c);
    act("t-ali");
    check(other, "shm: baskasinin payi ayri");
    linuxfs_unlink("/dev/shm/a");
    bool held = vfs_write(b, page, 1) == -ZX_ENOSPC;
    vfs_close(a);
    check(held && vfs_write(b, page, 4096) == 4096, "shm: silinen dosya kapaninca payi geri doner");
    linuxfs_unlink("/dev/shm/b");
    vfs_close(b);
    g_linuxfs_shm_pages = 0;

    char name[32];
    uint32_t made = 0;
    for (; made <= LINUXFS_SHM_FILES; made++) {
        ksprintf(name, "/dev/shm/%d", (int)made);
        if (!opens(name, rw)) break;
    }
    check(made == LINUXFS_SHM_FILES && list("/dev/shm", "1023", &found) == (int)LINUXFS_SHM_FILES && found, "shm: dosya sayisi siniri");
    for (uint32_t i = 0; i < made; i++) { ksprintf(name, "/dev/shm/%d", (int)i); linuxfs_unlink(name); }
    check(list("/dev/shm", "1", &found) == 0, "shm: hepsi silindi");
}

static void test_leak(chk_t check) {
    static const char *const paths[] = { "/proc/self/maps", "/proc/self/status", "/proc/cpuinfo", "/proc/self/fd", "/dev/urandom", "/proc/yok", "/dev/shm/s" };
    char word[16];
    uint32_t used = 0;
    /* Öteki görevler araya girmesin: heap sayısı yalnızca bu döngünündür */
    uint32_t fl = irq_save();
    for (uint32_t i = 0; i < 1000 + 7; i++) {
        if (i == 7) used = kheap_get_used_size();
        const char *p = paths[i % 7];
        int32_t fd = linuxfs_open(p, i % 7 == 6 ? ZX_O_RDWR | ZX_O_CREAT : 0);
        vfs_readdir(fd, 0);
        vfs_read(fd, word, sizeof(word));
        if (fd >= 0) vfs_close(fd);
        vfs_node_t *n = linuxfs_lookup(p);
        if (n) linuxfs_release(n);
        if (i % 7 == 6) linuxfs_unlink(p);
    }
    /* Heap blok bölerken başlıkları da sayar: küçük oynama sızıntı değildir */
    uint32_t now = kheap_get_used_size();
    irq_restore(fl);
    if (!check(now <= used + 256, "1000 acilis: heap sizintisi yok")) serial_printf("       %d bayt\n", (int)(now - used));

    /* Açık metinlerin toplamı sınırlı: kernel heap'i doldurulamaz */
    static int32_t fds[VFS_MAX_FDS];
    int n = 0;
    used = kheap_get_used_size();
    while (n < VFS_MAX_FDS && (fds[n] = linuxfs_open("/proc/cpuinfo", 0)) >= 0) n++;
    uint32_t held = kheap_get_used_size() - used;
    int32_t err = fds[n < VFS_MAX_FDS ? n : 0];
    for (int i = 0; i < n; i++) vfs_close(fds[i]);
    check((err == -ZX_ENOMEM || err == -ZX_ENFILE) && held < (6u << 20) && opens("/proc/cpuinfo", 0), "acik dosyalar kernel heap'ini dolduramaz");
}

void selftest_linuxfs(chk_t check, void (*act)(const char *user)) {
    g_buf = kmalloc(2 * BIG + 8);
    if (!check(g_buf != NULL, "tampon")) return;
    check(fails_with("/proc/self", -ZX_ENOENT) && linuxfs_open("/dev/shm/x", ZX_O_RDWR | ZX_O_CREAT) == -ZX_EPERM, "kernel thread'inin kullanicisi yok");
    act("t-ali");
    int files = 0, bad = walk("/proc", 0, &files) + walk("/dev", 0, &files);
    check(!bad && files == 22, "her dosya parca parca ve tek okumada ayni, yazilamaz");
    test_global(check);
    test_paths(check);
    test_fds(check);
    test_devices(check);
    test_process(check, act);
    test_shm(check, act);
    test_leak(check);
    act(NULL);
    kfree(g_buf);
}
