/* Linux'ta bir programın (ve bütün çocuklarının) sistem çağrılarını sayar.
 * ZeruX'un Linux kapısı için "ne istiyor, neyi eksik olsa da çalışıyor" sorusunu yanıtlar.
 *
 *   make -C tools/linux
 *   ./trace [-t saniye] [-n çağrı,çağrı] [-o rapor] program [parametre...]
 *
 * -t: süre dolunca rapor yazılır, izlenenler kapatılır.   -n: bu çağrılar çalıştırılmaz, -ENOSYS döner.
 * Rapor: N çağrı satırları, D ayrıntı satırları (yol, ioctl, futex işlemi...), P işlem satırları.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_NR 600
static const char *const NAME[MAX_NR] = {
#include "names.h"
};

/* ── Sayaçlar ──────────────────────────────────────────────────────────── */

typedef struct { char *key; unsigned long n; } cell_t;
#define CELLS 65536
static cell_t g_cell[CELLS];

static void count(const char *fmt, ...) {
    char key[420];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(key, sizeof(key), fmt, ap);
    va_end(ap);
    uint32_t h = 2166136261u;
    for (const char *p = key; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (uint32_t i = 0; i < CELLS; i++) {
        cell_t *c = &g_cell[(h + i) % CELLS];
        if (!c->key) c->key = strdup(key);
        if (!strcmp(c->key, key)) { c->n++; return; }
    }
}

/* ── İzlenen thread'ler ────────────────────────────────────────────────── */

typedef struct { pid_t tid, tgid; long nr; uint64_t a[6]; char role[24]; } thr_t;
#define THREADS 4096
static thr_t g_thr[THREADS];
static uint8_t g_deny[MAX_NR];

static void identify(thr_t *t) {
    char path[64], buf[4096] = "", *line;
    snprintf(path, sizeof(path), "/proc/%d/status", t->tid);
    FILE *f = fopen(path, "r");
    t->tgid = t->tid;
    while (f && (line = fgets(buf, sizeof(buf), f))) if (sscanf(line, "Tgid: %d", &t->tgid) == 1) break;
    if (f) fclose(f);
    snprintf(path, sizeof(path), "/proc/%d/cmdline", t->tgid);
    size_t n = 0;
    if ((f = fopen(path, "r"))) { n = fread(buf, 1, sizeof(buf) - 1, f); fclose(f); }
    buf[n] = '\0';
    const char *base = strrchr(buf, '/'), *last = buf;
    int content = 0;
    for (char *p = buf; p < buf + n; p += strlen(p) + 1) { if (!strcmp(p, "-contentproc")) content = 1; if (*p) last = p; }
    snprintf(t->role, sizeof(t->role), "%s", content ? last : base ? base + 1 : *buf ? buf : "?");
    for (char *p = t->role; *p; p++) if (*p <= ' ') *p = '_';
}

static thr_t *thread(pid_t tid) {
    thr_t *empty = NULL;
    for (int i = 0; i < THREADS; i++) {
        thr_t *t = &g_thr[(tid + i) % THREADS];
        if (t->tid == tid) return t;
        if (!t->tid && !empty) empty = t;
        if (!t->tid) break;
    }
    if (!empty) { fprintf(stderr, "trace: too many threads\n"); exit(2); }
    *empty = (thr_t){ .tid = tid, .nr = -1 };
    identify(empty);
    return empty;
}

static size_t peek(pid_t tid, uint64_t addr, void *out, size_t n) {
    struct iovec l = { out, n }, r = { (void *)addr, n };
    ssize_t got = addr ? process_vm_readv(tid, &l, 1, &r, 1, 0) : 0;
    return got > 0 ? (size_t)got : 0;
}

/* Yol; sayılar N olur (/proc/1234/maps -> /proc/N/maps) */
static void path_of(pid_t tid, uint64_t addr, char *out, size_t cap) {
    char raw[256];
    size_t n = 0;
    while (n < sizeof(raw) - 1) {                    /* sayfa sınırını aşan okuma bütünüyle başarısız olur */
        size_t part = 4096 - ((addr + n) & 4095);
        if (part > sizeof(raw) - 1 - n) part = sizeof(raw) - 1 - n;
        size_t got = peek(tid, addr + n, raw + n, part);
        if (!got) break;
        if (memchr(raw + n, 0, got)) { n += got; break; }
        n += got;
    }
    raw[n] = '\0';
    size_t o = 0;
    for (const char *p = raw; *p && o < cap - 1; ) {
        if (p > raw && p[-1] == '/' && *p >= '0' && *p <= '9') {
            const char *q = p;
            while (*q >= '0' && *q <= '9') q++;
            if (!*q || *q == '/') { out[o++] = 'N'; p = q; continue; }
        }
        out[o++] = *p <= ' ' ? '_' : *p;
        p++;
    }
    out[o] = '\0';
}

static void address(thr_t *t, const char *call, uint64_t addr, uint64_t len) {
    union { struct sockaddr s; struct sockaddr_un u; char b[128]; } a;
    memset(&a, 0, sizeof(a));
    if (!peek(t->tid, addr, &a, len < sizeof(a) - 1 ? len : sizeof(a) - 1)) return;
    if (a.s.sa_family == AF_UNIX) count("D %s unix %s%s", call, a.u.sun_path[0] ? "" : "@", a.u.sun_path[0] ? a.u.sun_path : a.u.sun_path + 1);
    else count("D %s family=%d", call, a.s.sa_family);
}

/* Ortamı belirleyen parametreler */
static void detail(thr_t *t, long r) {
    const uint64_t *a = t->a;
    const char *res = r < 0 && r > -4096 ? "ERR" : "ok";
    char p[256];
    switch (t->nr) {
        case SYS_open: case SYS_stat: case SYS_lstat: case SYS_access: case SYS_readlink: case SYS_statfs:
        case SYS_unlink: case SYS_mkdir: case SYS_chdir: case SYS_rmdir: case SYS_chmod:
            path_of(t->tid, a[0], p, sizeof(p));
            count("D %s %s %s", NAME[t->nr], res, p); break;
        case SYS_openat: case SYS_newfstatat: case SYS_faccessat: case SYS_faccessat2: case SYS_readlinkat: case SYS_statx: case SYS_unlinkat: case SYS_inotify_add_watch:
            path_of(t->tid, a[1], p, sizeof(p));
            count("D %s %s %s", NAME[t->nr], res, p);
            if (t->nr == SYS_openat) count("D openat-flags 0x%lx", (long)a[2]);
            break;
        case SYS_ioctl:       count("D ioctl 0x%lx %s", (long)(uint32_t)a[1], res); break;
        case SYS_fcntl:       count("D fcntl cmd=%ld %s", (long)a[1], res); break;
        case SYS_futex:       count("D futex op=0x%lx", (long)(uint32_t)a[1]); break;
        case SYS_prctl:       count("D prctl op=%ld %s", (long)(int)a[0], res); break;
        case SYS_arch_prctl:  count("D arch_prctl 0x%lx %s", (long)a[0], res); break;
        case SYS_mmap:        count("D mmap prot=%ld flags=0x%lx %s%s", (long)a[2], (long)a[3], (long)a[4] >= 0 && !(a[3] & 0x20) ? "file " : "", res);
                              if (a[1] >= 1ull << 30) count("D mmap-big %llu-MB prot=%ld flags=0x%lx %s", (unsigned long long)(a[1] >> 20), (long)a[2], (long)a[3], res);
                              break;
        case SYS_mprotect:    count("D mprotect prot=%ld %s", (long)a[2], res); break;
        case SYS_mremap:      count("D mremap flags=%ld %s", (long)a[3], res); break;
        case SYS_madvise:     count("D madvise %ld %s", (long)a[2], res); break;
        case SYS_socket:      count("D socket family=%ld type=0x%lx proto=%ld %s", (long)a[0], (long)a[1], (long)a[2], res); break;
        case SYS_socketpair:  count("D socketpair family=%ld type=0x%lx %s", (long)a[0], (long)a[1], res); break;
        case SYS_setsockopt:  count("D setsockopt level=%ld opt=%ld %s", (long)a[1], (long)a[2], res); break;
        case SYS_getsockopt:  count("D getsockopt level=%ld opt=%ld %s", (long)a[1], (long)a[2], res); break;
        case SYS_connect:     address(t, r == 0 || r == -EINPROGRESS ? "connect ok" : "connect ERR", a[1], a[2]); break;
        case SYS_bind:        address(t, "bind", a[1], a[2]); break;
        case SYS_clone:       count("D clone flags=0x%lx %s", (long)a[0], res); break;
        case SYS_unshare:     count("D unshare flags=0x%lx %s", (long)a[0], res); break;
        case SYS_clone3: {
            uint64_t f = 0;
            peek(t->tid, a[0], &f, 8);
            count("D clone3 flags=0x%llx %s", (unsigned long long)f, res);
            break;
        }
        case SYS_sendmsg: case SYS_recvmsg: {
            struct msghdr m;
            struct cmsghdr c;
            if (r >= 0 && peek(t->tid, a[1], &m, sizeof(m)) == sizeof(m) && m.msg_controllen >= sizeof(c) &&
                peek(t->tid, (uint64_t)m.msg_control, &c, sizeof(c)) == sizeof(c))
                count("D %s-control level=%d type=%d", NAME[t->nr], c.cmsg_level, c.cmsg_type);
            break;
        }
        case SYS_epoll_ctl:   { uint32_t e = 0; peek(t->tid, a[3], &e, 4); count("D epoll_ctl op=%ld events=0x%x %s", (long)a[1], e, res); break; }
        case SYS_clock_gettime: count("D clock_gettime id=%ld", (long)(int)a[0]); break;
        case SYS_clock_nanosleep: count("D clock_nanosleep id=%ld flags=%ld", (long)(int)a[0], (long)a[1]); break;
        case SYS_rt_sigaction:  if (a[1]) count("D sigaction signal=%ld %s", (long)a[0], res); break;
        case SYS_tgkill:        count("D tgkill signal=%ld %s", (long)a[2], res); break;
        case SYS_prlimit64:     count("D prlimit64 which=%ld set=%d %s", (long)a[1], a[2] != 0, res); break;
        case SYS_memfd_create:  path_of(t->tid, a[0], p, sizeof(p)); count("D memfd_create flags=0x%lx %s %s", (long)a[1], res, p); break;
        case SYS_eventfd2:      count("D eventfd2 flags=0x%lx %s", (long)a[1], res); break;
        case SYS_seccomp:       count("D seccomp op=%ld flags=%ld %s", (long)a[0], (long)a[1], res); break;
        default: break;
    }
}

static void on_syscall(thr_t *t) {
    struct __ptrace_syscall_info s;
    if (ptrace(PTRACE_GET_SYSCALL_INFO, t->tid, sizeof(s), &s) <= 0) return;
    if (s.op == PTRACE_SYSCALL_INFO_ENTRY) {
        t->nr = s.entry.nr < MAX_NR ? (long)s.entry.nr : -1;
        for (int i = 0; i < 6; i++) t->a[i] = s.entry.args[i];
        /* Dönmeyen çağrılar (exit) ve sürerken biten thread'ler de sayılsın */
        if (t->nr >= 0) count("N %s %s", NAME[t->nr] ? NAME[t->nr] : "?", t->role);
        if (t->nr == SYS_execve) {                       /* başarılı execve'den sonra yol artık bellekte yoktur */
            char p[256];
            path_of(t->tid, t->a[0], p, sizeof(p));
            count("D execve %s", p);
        }
        if (t->nr >= 0 && g_deny[t->nr]) {
            struct user_regs_struct r;
            ptrace(PTRACE_GETREGS, t->tid, 0, &r);
            r.orig_rax = -1;
            ptrace(PTRACE_SETREGS, t->tid, 0, &r);
        }
    } else if (s.op == PTRACE_SYSCALL_INFO_EXIT && t->nr >= 0) {
        long r = s.exit.rval;
        if (g_deny[t->nr]) {
            struct user_regs_struct u;
            ptrace(PTRACE_GETREGS, t->tid, 0, &u);
            u.rax = -ENOSYS;
            ptrace(PTRACE_SETREGS, t->tid, 0, &u);
            r = -ENOSYS;
        }
        if (r < 0 && r > -4096) count("E %s %s", NAME[t->nr] ? NAME[t->nr] : "?", strerrorname_np((int)-r));
        detail(t, r);
        t->nr = -1;
    }
}

/* ── Rapor ─────────────────────────────────────────────────────────────── */

static int entries(const char *fmt, pid_t p) {
    char path[64];
    snprintf(path, sizeof(path), fmt, p);
    DIR *d = opendir(path);
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d)); ) n += e->d_name[0] != '.';
    if (d) closedir(d);
    return n;
}

static long field(const char *fmt, pid_t p, const char *key) {          /* key NULL: satır sayısı */
    char path[64], line[512];
    snprintf(path, sizeof(path), fmt, p);
    FILE *f = fopen(path, "r");
    long v = 0;
    while (f && fgets(line, sizeof(line), f)) {
        if (!key) v++;
        else if (!strncmp(line, key, strlen(key))) { v = atol(line + strlen(key)); break; }
    }
    if (f) fclose(f);
    return v;
}

static int by_key(const void *a, const void *b) {
    const cell_t *x = a, *y = b;
    if (!x->key || !y->key) return !x->key - !y->key;
    return x->key[0] != y->key[0] ? x->key[0] - y->key[0] : x->n != y->n ? (x->n < y->n) - (x->n > y->n) : strcmp(x->key, y->key);
}

static void report(FILE *o) {
    for (int i = 0; i < THREADS; i++) {
        pid_t p = g_thr[i].tid;
        if (!p || p != g_thr[i].tgid || !field("/proc/%d/status", p, "VmPeak:")) continue;
        fprintf(o, "P %s threads=%d fds=%d maps=%ld pss_kb=%ld virtual_kb=%ld\n", g_thr[i].role, entries("/proc/%d/task", p),
                entries("/proc/%d/fd", p), field("/proc/%d/maps", p, NULL), field("/proc/%d/smaps_rollup", p, "Pss:"), field("/proc/%d/status", p, "VmPeak:"));
    }
    qsort(g_cell, CELLS, sizeof(cell_t), by_key);
    for (int i = 0; i < CELLS && g_cell[i].key; i++) fprintf(o, "%c %lu%s\n", g_cell[i].key[0], g_cell[i].n, g_cell[i].key + 1);
    fflush(o);
}

static volatile sig_atomic_t g_stop;
static void on_alarm(int s) { (void)s; g_stop = 1; }

int main(int argc, char **argv) {
    int secs = 0, opt;
    FILE *out = stdout;
    while ((opt = getopt(argc, argv, "+t:n:o:")) != -1) {
        if (opt == 't') secs = atoi(optarg);
        else if (opt == 'o') { if (!(out = fopen(optarg, "we"))) { perror(optarg); return 2; } }
        else if (opt == 'n') {
            for (char *s = strtok(optarg, ","); s; s = strtok(NULL, ",")) {
                int i = 0;
                while (i < MAX_NR && (!NAME[i] || strcmp(NAME[i], s))) i++;
                if (i == MAX_NR) { fprintf(stderr, "trace: unknown call %s\n", s); return 2; }
                g_deny[i] = 1;
            }
        } else return 2;
    }
    if (optind >= argc) { fprintf(stderr, "usage: trace [-t seconds] [-n call,...] [-o file] program...\n"); return 2; }

    pid_t child = fork();
    if (!child) { raise(SIGSTOP); execvp(argv[optind], argv + optind); perror(argv[optind]); _exit(127); }
    int st;
    waitpid(child, &st, WUNTRACED);
    long opts = PTRACE_O_TRACESYSGOOD | PTRACE_O_TRACECLONE | PTRACE_O_TRACEFORK | PTRACE_O_TRACEVFORK | PTRACE_O_TRACEEXEC | PTRACE_O_EXITKILL;
    if (ptrace(PTRACE_SEIZE, child, 0, opts) < 0) { perror("ptrace"); kill(child, SIGKILL); return 2; }
    kill(child, SIGCONT);
    struct sigaction sa = { .sa_handler = on_alarm };
    sigaction(SIGALRM, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    alarm((unsigned)secs);

    while (!g_stop) {
        pid_t tid = waitpid(-1, &st, __WALL);
        if (tid < 0) { if (errno == EINTR) continue; break; }
        thr_t *t = thread(tid);
        if (WIFSIGNALED(st)) count("S killed-by=%s %s", sigabbrev_np(WTERMSIG(st)), t->role);
        if (WIFEXITED(st) || WIFSIGNALED(st)) { t->tid = -1; continue; }       /* -1: arama zinciri kopmasın */
        int sig = WSTOPSIG(st), event = st >> 16, pass = 0;
        if (sig == (SIGTRAP | 0x80)) on_syscall(t);
        else if (event == PTRACE_EVENT_EXEC) identify(t);
        else if (event == PTRACE_EVENT_STOP) {
            if (sig != SIGTRAP) { ptrace(PTRACE_LISTEN, tid, 0, 0); continue; }
        } else if (!event) { pass = sig; count("S %s %s", sigabbrev_np(sig), t->role); }
        ptrace(PTRACE_SYSCALL, tid, 0, (long)pass);
    }
    report(out);
    return 0;
}
