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
#include <sys/stat.h>

int errno = 0;

int syscall0(int eax) {
    int ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax) : "memory");
    return ret;
}

int syscall1(int eax, int ebx) {
    int ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx) : "memory");
    return ret;
}

int syscall2(int eax, int ebx, int ecx) {
    int ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx), "c"(ecx) : "memory");
    return ret;
}

int syscall3(int eax, int ebx, int ecx, int edx) {
    int ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx), "c"(ecx), "d"(edx) : "memory");
    return ret;
}

int syscall4(int eax, int ebx, int ecx, int edx, int esi) {
    int ret;
    __asm__ volatile ("int $0x80" : "=a"(ret) : "a"(eax), "b"(ebx), "c"(ecx), "d"(edx), "S"(esi) : "memory");
    return ret;
}

/* Negatif dönüşü errno'ya çevir. Kernel'in eski "-1" dönüşleri EPERM olarak görünür. */
static int sc_ret(int r) {
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return r;
}

/* ── Dosya G/Ç ─────────────────────────────────────────────────────────── */
int write(int fd, const void *buf, int count) { return sc_ret(syscall3(SYS_WRITE, fd, (int)buf, count)); }
int read(int fd, void *buf, int count)        { return sc_ret(syscall3(SYS_READ, fd, (int)buf, count)); }
int open(const char *path, int flags)         { return sc_ret(syscall2(SYS_OPEN, (int)path, flags)); }
int close(int fd)                             { return sc_ret(syscall1(SYS_CLOSE, fd)); }
int creat(const char *path)                   { return open(path, O_CREAT | O_WRONLY | O_TRUNC); }
int lseek(int fd, int offset, int whence)     { return sc_ret(syscall3(SYS_LSEEK, fd, offset, whence)); }
int dup(int fd)                               { return sc_ret(syscall1(SYS_DUP, fd)); }
int dup2(int oldfd, int newfd)                { return sc_ret(syscall2(SYS_DUP2, oldfd, newfd)); }
int pipe(int fds[2])                          { return sc_ret(syscall1(SYS_PIPE, (int)fds)); }
int unlink(const char *path)                  { return sc_ret(syscall1(SYS_UNLINK, (int)path)); }
int mkdir(const char *path)                   { return sc_ret(syscall1(SYS_MKDIR, (int)path)); }
int pcm_open(void)                            { return sc_ret(syscall0(ZX_SYS_PCM_OPEN)); }
int event_open(int history)                   { return sc_ret(syscall1(ZX_SYS_EVENT_OPEN, history)); }
int umount(const char *path)                  { return sc_ret(syscall1(ZX_SYS_UMOUNT, (int)path)); }
int rmdir(const char *path)                   { return sc_ret(syscall1(SYS_RMDIR, (int)path)); }
int rename(const char *from, const char *to)  { return sc_ret(syscall2(ZX_SYS_RENAME, (int)from, (int)to)); }
int kill_pid(int pid)                         { return sc_ret(syscall1(ZX_SYS_KILL, pid)); }
int sec_caps(void)                            { return sc_ret(syscall2(ZX_SYS_SEC, ZX_SEC_GET, 0)); }
int sec_data_dir(char *out, int size) {
    int r = sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_DATA_DIR, (int)out, size));
    if (r < 0) return -1;
    return mkdir(out) == 0 || errno == EEXIST ? 0 : -1;
}
int sec_user(char *out, int size)             { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_USER, (int)out, size)) < 0 ? -1 : 0; }
int sec_login(const char *user, int keep)     { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_LOGIN, (int)user, keep)); }
int sec_client(const char *user)              { return sc_ret(syscall2(ZX_SYS_SEC, ZX_SEC_CLIENT, (int)user)); }
int sec_attempt(const char *user, int ok)     { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_ATTEMPT, (int)user, ok)); }
int sec_owner(const char *path, char out[ZX_USER_MAX]) { return sc_ret(syscall3(ZX_SYS_SEC, ZX_SEC_OWNER, (int)path, (int)out)); }
int sec_drop(int caps)                        { return sc_ret(syscall2(ZX_SYS_SEC, ZX_SEC_DROP, caps)); }
int chdir(const char *path)                   { return sc_ret(syscall1(SYS_CHDIR, (int)path)); }
int stat(const char *path, struct stat *st)   { return sc_ret(syscall2(SYS_STAT, (int)path, (int)st)); }
int fstat(int fd, struct stat *st)            { return sc_ret(syscall2(SYS_FSTAT, fd, (int)st)); }

char *getcwd(char *buf, int size) {
    if (sc_ret(syscall2(SYS_GETCWD, (int)buf, size)) < 0) return 0;
    return buf;
}

struct dirent *readdir(int fd, int index) {
    static struct dirent ent;
    int r = syscall3(SYS_READDIR, fd, index, (int)&ent);
    if (r < 0) { errno = -r; return 0; }
    return (r == 1) ? &ent : 0;
}

int creat_fat0(const char *path) {
    return sc_ret(syscall1(SYS_CREAT, (int)path)) < 0 ? -1 : 0;
}

/* ── İşlemler ──────────────────────────────────────────────────────────── */
int  getpid(void)  { return syscall0(SYS_GETPID); }
int  getppid(void) { return syscall0(SYS_GETPPID); }
void yield(void)   { syscall0(SYS_YIELD); }
void sleep(int ms) { syscall1(SYS_SLEEP, ms); }
int  uptime_ms(void) { return syscall1(ZX_SYS_TIME, 0) * 10; }

void exit(int status) {
    syscall1(SYS_EXIT, status);
    for (;;) { }
}

int waitpid(int pid) { return syscall1(SYS_WAITPID, pid); }

/* POSIX wait(): herhangi bir çocuğu bekler, pid döndürür, çıkış kodu *status'a */
int wait(int *status)                 { return sc_ret(syscall3(SYS_WAIT, -1, (int)status, 0)); }
int wait_pid(int pid, int *status)    { return sc_ret(syscall3(SYS_WAIT, pid, (int)status, 0)); }
int wait_nohang(int pid, int *status) { return sc_ret(syscall3(SYS_WAIT, pid, (int)status, ZX_WNOHANG)); }

#include <poll.h>
int poll(struct pollfd *fds, unsigned int nfds, int timeout_ms) {
    return sc_ret(syscall3(SYS_POLL, (int)fds, (int)nfds, timeout_ms));
}

int spawnve(const char *path, const char **argv, char *const *envp) {
    return sc_ret(syscall3(SYS_SPAWNVE, (int)path, (int)argv, (int)envp));
}

int spawn(const char *path, const char **argv) {
    return spawnve(path, argv, environ);
}

int execve(const char *path, const char **argv, char *const *envp) {
    return sc_ret(syscall3(SYS_EXECVE, (int)path, (int)argv, (int)envp));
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
    return sc_ret(syscall3(SYS_BIND, sockfd, (int)addr, (int)addrlen));
}

int listen(int sockfd, int backlog) {
    return sc_ret(syscall2(SYS_LISTEN, sockfd, backlog));
}

int accept(int sockfd, struct sockaddr *addr, unsigned int *addrlen) {
    return sc_ret(syscall3(SYS_ACCEPT, sockfd, (int)addr, (int)addrlen));
}

int connect(int sockfd, const struct sockaddr *addr, unsigned int addrlen) {
    return sc_ret(syscall3(SYS_CONNECT, sockfd, (int)addr, (int)addrlen));
}

int sendto(int sockfd, const void *buf, int len, int flags, const struct sockaddr_in *to, unsigned int tolen) {
    if (len < 0 || (to && tolen < sizeof(*to))) { errno = EINVAL; return -1; }
    struct zx_msg m = { (uint32_t)buf, (uint32_t)len, (uint32_t)flags, to ? to->sin_addr : 0, to ? to->sin_port : 0, 0 };
    return sc_ret(syscall2(SYS_SENDTO, sockfd, (int)&m));
}

int recvfrom(int sockfd, void *buf, int len, int flags, struct sockaddr_in *from, unsigned int *fromlen) {
    if (len < 0) { errno = EINVAL; return -1; }
    struct zx_msg m = { (uint32_t)buf, (uint32_t)len, (uint32_t)flags, 0, 0, 0 };
    int r = sc_ret(syscall2(SYS_RECVFROM, sockfd, (int)&m));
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
        case EPROTONOSUPPORT: return tr("Protocol not supported (no HTTPS)");
        case EOPNOTSUPP:   return tr("Not supported on this socket");
        case EADDRINUSE:   return tr("Port in use");
        case ENOTCONN:     return tr("Not connected");
        case ETIMEDOUT:    return tr("Timed out: no response");
        case ECONNREFUSED: return tr("Connection refused");
        default:           return tr("Unknown error");
    }
}
