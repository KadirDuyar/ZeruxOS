/* =============================================================================
 * ZeruX libc — POSIX syscall sarmalayıcıları
 * =============================================================================
 * Kernel hata durumunda -errno döndürür; buradaki sarmalayıcılar bunu errno'ya
 * yazar ve -1 döndürür (POSIX kuralı). Numaralar: include/zerux/abi.h
 */
#include "syscall.h"
#include "dirent.h"
#include "string.h"
#include "lang.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>

__thread int errno;

intptr_t syscall0(intptr_t eax) {
    intptr_t ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax) : "memory");
    return ret;
}

intptr_t syscall1(intptr_t eax, intptr_t ebx) {
    intptr_t ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx) : "memory");
    return ret;
}

intptr_t syscall2(intptr_t eax, intptr_t ebx, intptr_t ecx) {
    intptr_t ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx), "c"(ecx) : "memory");
    return ret;
}

intptr_t syscall3(intptr_t eax, intptr_t ebx, intptr_t ecx, intptr_t edx) {
    intptr_t ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx), "c"(ecx), "d"(edx) : "memory");
    return ret;
}

intptr_t syscall4(intptr_t eax, intptr_t ebx, intptr_t ecx, intptr_t edx, intptr_t esi) {
    intptr_t ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx), "c"(ecx), "d"(edx), "S"(esi) : "memory");
    return ret;
}

/* Negatif dönüşü errno'ya çevir. Kernel'in eski "-1" dönüşleri EPERM olarak görünür. */
static int sc_ret(intptr_t r) {
    if (r < 0) {
        errno = (int)-r;
        return -1;
    }
    return (int)r;
}

/* ── Bellek bölgeleri ──────────────────────────────────────────────────── */
void *mmap(void *addr, size_t len, int prot, int flags, int fd, long offset) {
    struct zx_mmap m = { (uintptr_t)addr, len, (uint32_t)prot, (uint32_t)flags, fd, 0, (uint64_t)offset };
    intptr_t r = syscall1(ZX_SYS_MMAP, (intptr_t)&m);
    if (r > 0) return (void *)r;
    errno = (int)-r;
    return MAP_FAILED;
}
int munmap(void *addr, size_t len)             { return sc_ret(syscall2(ZX_SYS_MUNMAP, (intptr_t)addr, (intptr_t)len)); }
int madvise(void *addr, size_t len, int advice) { return sc_ret(syscall3(ZX_SYS_MADVISE, (intptr_t)addr, (intptr_t)len, advice)); }
int mprotect(void *addr, size_t len, int prot) { return sc_ret(syscall3(ZX_SYS_MPROTECT, (intptr_t)addr, (intptr_t)len, prot)); }
int epoll_create1(int flags)                  { return sc_ret(syscall3(ZX_SYS_FD_NEW, ZX_FD_EPOLL, 0, flags)); }
int eventfd(unsigned count, int flags)        { return sc_ret(syscall3(ZX_SYS_FD_NEW, ZX_FD_EVENTFD, (intptr_t)count, flags)); }
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev) {
    struct zx_epoll_ctl c = { fd, ev ? ev->events : 0, ev ? ev->data.u64 : 0 };
    return sc_ret(syscall3(ZX_SYS_EPOLL_CTL, epfd, op, (intptr_t)&c));
}
int epoll_wait(int epfd, struct epoll_event *evs, int max, int timeout_ms) {
    struct zx_epoll_wait w = { (uintptr_t)evs, max, timeout_ms };
    return sc_ret(syscall2(ZX_SYS_EPOLL_WAIT, epfd, (intptr_t)&w));
}
int memfd_create(const char *name, unsigned flags) {
    (void)name;
    return flags ? sc_ret(-EINVAL) : sc_ret(syscall1(ZX_SYS_SHM, ZX_SHM_CREATE));
}

/* ── Dosya G/Ç ─────────────────────────────────────────────────────────── */
int write(int fd, const void *buf, int count) { return sc_ret(syscall3(SYS_WRITE, fd, (intptr_t)buf, count)); }
int read(int fd, void *buf, int count)        { return sc_ret(syscall3(SYS_READ, fd, (intptr_t)buf, count)); }
static int pio(int call, int fd, const void *buf, int count, long offset) {
    struct zx_pio p = { (uintptr_t)buf, count < 0 ? ~0ull : (unsigned)count, offset < 0 ? ~0ull : (unsigned long)offset };
    return sc_ret(syscall2(call, fd, (intptr_t)&p));
}
int pread(int fd, void *buf, int count, long offset)        { return pio(ZX_SYS_PREAD, fd, buf, count, offset); }
int pwrite(int fd, const void *buf, int count, long offset) { return pio(ZX_SYS_PWRITE, fd, buf, count, offset); }
int ftruncate(int fd, long length)            { return sc_ret(syscall2(ZX_SYS_FTRUNCATE, fd, (intptr_t)length)); }
int open(const char *path, int flags)         { return sc_ret(syscall2(SYS_OPEN, (intptr_t)path, flags)); }
int close(int fd)                             { return sc_ret(syscall1(SYS_CLOSE, fd)); }
int creat(const char *path)                   { return open(path, O_CREAT | O_WRONLY | O_TRUNC); }
int lseek(int fd, int offset, int whence)     { return sc_ret(syscall3(SYS_LSEEK, fd, offset, whence)); }
int dup(int fd)                               { return sc_ret(syscall1(SYS_DUP, fd)); }
int dup2(int oldfd, int newfd)                { return sc_ret(syscall2(SYS_DUP2, oldfd, newfd)); }
int pipe(int fds[2])                          { return sc_ret(syscall1(SYS_PIPE, (intptr_t)fds)); }
int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    int arg = cmd == F_GETFD || cmd == F_GETFL ? 0 : va_arg(ap, int);
    va_end(ap);
    return sc_ret(syscall3(ZX_SYS_FCNTL, fd, cmd, arg));
}
/* Yeni açılmış fd'ye O_NONBLOCK ve O_CLOEXEC uygular */
static void fd_apply(int fd, int flags) {
    if (flags & O_NONBLOCK) fcntl(fd, F_SETFL, O_NONBLOCK);
    if (flags & O_CLOEXEC) fcntl(fd, F_SETFD, FD_CLOEXEC);
}
int pipe2(int fds[2], int flags) {
    if (flags & ~(O_NONBLOCK | O_CLOEXEC)) return sc_ret(-EINVAL);
    if (pipe(fds) < 0) return -1;
    fd_apply(fds[0], flags);
    fd_apply(fds[1], flags);
    return 0;
}
int unlink(const char *path)                  { return sc_ret(syscall1(SYS_UNLINK, (intptr_t)path)); }
int mkdir(const char *path)                   { return sc_ret(syscall1(SYS_MKDIR, (intptr_t)path)); }
int pcm_open(void)                            { return sc_ret(syscall0(ZX_SYS_PCM_OPEN)); }
int event_open(int history)                   { return sc_ret(syscall1(ZX_SYS_EVENT_OPEN, history)); }
int umount(const char *path)                  { return sc_ret(syscall1(ZX_SYS_UMOUNT, (intptr_t)path)); }
int rmdir(const char *path)                   { return sc_ret(syscall1(SYS_RMDIR, (intptr_t)path)); }
int rename(const char *from, const char *to)  { return sc_ret(syscall2(ZX_SYS_RENAME, (intptr_t)from, (intptr_t)to)); }
int kill_pid(int pid)                         { return sc_ret(syscall1(ZX_SYS_KILL, pid)); }
int sec_caps(void)                            { return sc_ret(syscall2(ZX_SYS_SEC, ZX_SEC_GET, 0)); }
int sec_data_dir(char *out, int size) {
    int r = sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_DATA_DIR, (intptr_t)out, size));
    if (r < 0) return -1;
    return mkdir(out) == 0 || errno == EEXIST ? 0 : -1;
}
int sec_user(char *out, int size)             { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_USER, (intptr_t)out, size)) < 0 ? -1 : 0; }
int sec_login(const char *user, int keep)     { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_LOGIN, (intptr_t)user, keep)); }
int sec_client(const char *user)              { return sc_ret(syscall2(ZX_SYS_SEC, ZX_SEC_CLIENT, (intptr_t)user)); }
int sec_attempt(const char *user, int ok)     { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_ATTEMPT, (intptr_t)user, ok)); }
int sec_owner(const char *path, char out[ZX_USER_MAX]) { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_OWNER, (intptr_t)path, (intptr_t)out)); }
int sec_drop(int caps)                        { return sc_ret(syscall2(ZX_SYS_SEC, ZX_SEC_DROP, caps)); }
int chdir(const char *path)                   { return sc_ret(syscall1(SYS_CHDIR, (intptr_t)path)); }
int stat(const char *path, struct stat *st)   { return sc_ret(syscall2(SYS_STAT, (intptr_t)path, (intptr_t)st)); }
int fstat(int fd, struct stat *st)            { return sc_ret(syscall2(SYS_FSTAT, fd, (intptr_t)st)); }

char *getcwd(char *buf, int size) {
    if (sc_ret(syscall2(SYS_GETCWD, (intptr_t)buf, size)) < 0) return 0;
    return buf;
}

struct dirent *readdir(int fd, int index) {
    static struct dirent ent;
    int r = syscall3(SYS_READDIR, fd, index, (intptr_t)&ent);
    if (r < 0) { errno = -r; return 0; }
    return (r == 1) ? &ent : 0;
}

int creat_fat0(const char *path) {
    return sc_ret(syscall1(SYS_CREAT, (intptr_t)path)) < 0 ? -1 : 0;
}

/* ── İşlemler ──────────────────────────────────────────────────────────── */
int  getpid(void)  { return syscall0(SYS_GETPID); }
int  getppid(void) { return syscall0(SYS_GETPPID); }
void yield(void)   { syscall0(SYS_YIELD); }
void sleep(int ms) { syscall1(SYS_SLEEP, ms); }
int getrandom_all(void *buf, uint32_t len) {
    for (uint32_t done = 0, part; done < len; done += part) {
        part = len - done < 256 ? len - done : 256;
        if (sc_ret(syscall3(ZX_SYS_RANDOM, (intptr_t)buf + (intptr_t)done, part, 0)) != (int)part) return -1;
    }
    return 0;
}
uint64_t uptime_ns(void) { uint64_t ns = 0; syscall2(ZX_SYS_TIME, ZX_TIME_NS, (intptr_t)&ns); return ns; }
int  uptime_ms(void) { return syscall1(ZX_SYS_TIME, 0) * 10; }

void exit(int status) {
    syscall1(SYS_EXIT, status);
    for (;;) { }
}

int waitpid(int pid) { return syscall1(SYS_WAITPID, pid); }

/* POSIX wait(): herhangi bir çocuğu bekler, pid döndürür, çıkış kodu *status'a */
int wait(int *status)                 { return sc_ret(syscall3(SYS_WAIT, -1, (intptr_t)status, 0)); }
int wait_pid(int pid, int *status)    { return sc_ret(syscall3(SYS_WAIT, pid, (intptr_t)status, 0)); }
int wait_nohang(int pid, int *status) { return sc_ret(syscall3(SYS_WAIT, pid, (intptr_t)status, ZX_WNOHANG)); }

#include <poll.h>
int poll(struct pollfd *fds, unsigned int nfds, int timeout_ms) {
    return sc_ret(syscall3(SYS_POLL, (intptr_t)fds, (int)nfds, timeout_ms));
}

int spawnve(const char *path, const char **argv, char *const *envp) {
    return sc_ret(syscall3(SYS_SPAWNVE, (intptr_t)path, (intptr_t)argv, (intptr_t)envp));
}

int spawn(const char *path, const char **argv) {
    return spawnve(path, argv, environ);
}

int execve(const char *path, const char **argv, char *const *envp) {
    return sc_ret(syscall3(SYS_EXECVE, (intptr_t)path, (intptr_t)argv, (intptr_t)envp));
}

int execv(const char *path, const char **argv) {
    return execve(path, argv, environ);
}

/* $PATH araması (execvp gibi): önce "<ad>", sonra "<ad>.elf". Bulunursa yolu out'a yazar. */
int path_find(const char *file, char *out, int out_sz) {
    for (const char *c = file; *c; c++) {
        if (*c == '/') {
            int n = strlen(file);
            if (n >= out_sz) { errno = ENAMETOOLONG; return -1; }
            strcpy(out, file);
            return 0;
        }
    }
    int flen = strlen(file);
    if (flen == 0 || flen > 64) { errno = ENOENT; return -1; }

    const char *path = getenv("PATH");
    if (!path || !*path) path = "/disk/fat0/bin";

    while (*path) {
        const char *start = path;
        while (*path && *path != ':') path++;
        int dlen = (int)(path - start);
        if (*path == ':') path++;
        if (dlen == 0 || dlen + flen + 6 >= out_sz) continue;

        for (int variant = 0; variant < 2; variant++) {
            int o = 0;
            for (int i = 0; i < dlen; i++) out[o++] = start[i];
            if (out[o - 1] != '/') out[o++] = '/';
            for (int i = 0; i < flen; i++) {
                out[o++] = file[i];
            }
            if (variant == 1) { out[o++] = '.'; out[o++] = 'e'; out[o++] = 'l'; out[o++] = 'f'; }
            out[o] = '\0';

            struct stat st;
            if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return 0;
        }
    }
    /* 0.2'deki Türkçe program adları */
    static const char *const OLD[][2] = { { "ayar", "config" }, { "servis", "service" }, { "olay", "events" }, { "ses", "play" },
                                          { "muzik", "music" }, { "resim", "viewer" }, { "agpanel", "netpanel" }, { "sespanel", "soundpanel" } };
    for (unsigned i = 0; i < sizeof(OLD) / sizeof(OLD[0]); i++) if (!strcmp(file, OLD[i][0])) return path_find(OLD[i][1], out, out_sz);
    errno = ENOENT;
    return -1;
}

int spawnvp(const char *file, const char **argv) {
    char full[PATH_MAX];
    if (path_find(file, full, sizeof(full)) < 0) return -1;
    return spawnve(full, argv, environ);
}

int execvp(const char *file, const char **argv) {
    char full[PATH_MAX];
    if (path_find(file, full, sizeof(full)) < 0) return -1;
    return execve(full, argv, environ);
}

/* ── Soketler ──────────────────────────────────────────────────────────── */
int socket(int domain, int type, int protocol) {
    return sc_ret(syscall3(SYS_SOCKET, domain, type, protocol));
}

int bind(int sockfd, const struct sockaddr *addr, unsigned int addrlen) {
    return sc_ret(syscall3(SYS_BIND, sockfd, (intptr_t)addr, (int)addrlen));
}

int listen(int sockfd, int backlog) {
    return sc_ret(syscall2(SYS_LISTEN, sockfd, backlog));
}

int accept(int sockfd, struct sockaddr *addr, unsigned int *addrlen) {
    return sc_ret(syscall3(SYS_ACCEPT, sockfd, (intptr_t)addr, (intptr_t)addrlen));
}

int accept4(int sockfd, struct sockaddr *addr, unsigned int *addrlen, int flags) {
    if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) return sc_ret(-EINVAL);
    int fd = accept(sockfd, addr, addrlen);
    if (fd >= 0) fd_apply(fd, flags);
    return fd;
}

int getsockopt(int sockfd, int level, int name, void *val, unsigned int *len) {
    if (level != SOL_SOCKET || name != SO_ERROR) return sc_ret(-ENOPROTOOPT);
    if (!val || !len || *len < sizeof(int)) return sc_ret(-EINVAL);
    int e = sc_ret(syscall1(ZX_SYS_SOCK_ERROR, sockfd));
    if (e < 0) return -1;
    *(int *)val = e;
    *len = sizeof(int);
    return 0;
}

int connect(int sockfd, const struct sockaddr *addr, unsigned int addrlen) {
    return sc_ret(syscall3(SYS_CONNECT, sockfd, (intptr_t)addr, (int)addrlen));
}

int sendto(int sockfd, const void *buf, int len, int flags, const struct sockaddr_in *to, unsigned int tolen) {
    if (len < 0 || (to && tolen < sizeof(*to))) { errno = EINVAL; return -1; }
    struct zx_msg m = { (uintptr_t)buf, (uint32_t)len, (uint32_t)flags, to ? to->sin_addr : 0, to ? to->sin_port : 0, 0 };
    return sc_ret(syscall2(SYS_SENDTO, sockfd, (intptr_t)&m));
}

int recvfrom(int sockfd, void *buf, int len, int flags, struct sockaddr_in *from, unsigned int *fromlen) {
    if (len < 0) { errno = EINVAL; return -1; }
    struct zx_msg m = { (uintptr_t)buf, (uint32_t)len, (uint32_t)flags, 0, 0, 0 };
    int r = sc_ret(syscall2(SYS_RECVFROM, sockfd, (intptr_t)&m));
    if (r >= 0 && from) {
        memset(from, 0, sizeof(*from));
        from->sin_family = AF_INET;
        from->sin_port = m.port;
        from->sin_addr = m.addr;
        if (fromlen) *fromlen = sizeof(*from);
    }
    return r;
}

/* ── strerror ──────────────────────────────────────────────────────────── */
const char *strerror(int e) {
    switch (e) {
        case 0:            return tr("Success");
        case EPERM:        return tr("Permission denied");
        case ENOENT:       return tr("No such file or directory");
        case ESRCH:        return tr("No such process");
        case EIO:          return tr("Input/output error");
        case E2BIG:        return tr("Argument list too long");
        case ENOEXEC:      return tr("Not an executable file");
        case EBADF:        return tr("Bad file descriptor");
        case ECHILD:       return tr("No child process");
        case EAGAIN:       return tr("Temporarily unavailable");
        case ENOMEM:       return tr("Out of memory");
        case EACCES:       return tr("Access denied");
        case EFAULT:       return tr("Bad address");
        case EBUSY:        return tr("In use");
        case EEXIST:       return tr("File already exists");
        case EXDEV:        return tr("The target is on another disk");
        case ENODEV:       return tr("Not possible with this kind of file");
        case ENOTDIR:      return tr("Not a directory");
        case EISDIR:       return tr("Is a directory");
        case EINVAL:       return tr("Invalid argument");
        case ENFILE:       return tr("Too many open files in the system");
        case EMFILE:       return tr("Too many open files");
        case ENOSPC:       return tr("No space left");
        case ESPIPE:       return tr("Cannot seek");
        case EROFS:        return tr("Read-only file system");
        case EPIPE:        return tr("Broken pipe");
        case ERANGE:       return tr("Result too large");
        case ENAMETOOLONG: return tr("File name too long");
        case ENOSYS:       return tr("Not implemented");
        case ENOTEMPTY:    return tr("Directory not empty");
        case EPROTO:       return tr("Damaged or incomplete response");
        case EMSGSIZE:     return tr("Packet too large");
        case EOVERFLOW:    return tr("Value too large");
        case EPROTONOSUPPORT: return tr("Protocol not supported (no HTTPS)");
        case EOPNOTSUPP:   return tr("Not supported on this socket");
        case EADDRINUSE:   return tr("Port in use");
        case ENOPROTOOPT:  return tr("Option not available");
        case ECONNRESET:   return tr("Connection reset");
        case EISCONN:      return tr("Already connected");
        case EALREADY:
        case EINPROGRESS:  return tr("Connecting");
        case ENOTCONN:     return tr("Not connected");
        case ETIMEDOUT:    return tr("Timed out: no response");
        case ECONNREFUSED: return tr("Connection refused");
        default:           return tr("Unknown error");
    }
}
