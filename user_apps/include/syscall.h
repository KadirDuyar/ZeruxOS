#ifndef _USER_SYSCALL_H
#define _USER_SYSCALL_H

/* =============================================================================
 * ZeruX libc — syscall arayüzü
 * Numaralar, hata kodları ve bayraklar TEK KAYNAKTAN gelir: include/zerux/abi.h
 * (kernel ile birebir aynı dosya). Burada yalnızca POSIX adlarına eşlenir.
 * =============================================================================
 */

#include <stdint.h>
#include <zerux/abi.h>

/* ── Syscall numaraları (eski adlar korunur) ───────────────────────────── */
#define SYS_WRITE    ZX_SYS_WRITE
#define SYS_GETPID   ZX_SYS_GETPID
#define SYS_YIELD    ZX_SYS_YIELD
#define SYS_SLEEP    ZX_SYS_SLEEP
#define SYS_EXIT     ZX_SYS_EXIT
#define SYS_SPAWN    ZX_SYS_SPAWN
#define SYS_WAITPID  ZX_SYS_WAITPID
#define SYS_OPEN     ZX_SYS_OPEN
#define SYS_READ     ZX_SYS_READ
#define SYS_CLOSE    ZX_SYS_CLOSE
#define SYS_READDIR  ZX_SYS_READDIR
#define SYS_PIPE     ZX_SYS_PIPE
#define SYS_SBRK     ZX_SYS_SBRK
#define SYS_SOCKET   ZX_SYS_SOCKET
#define SYS_BIND     ZX_SYS_BIND
#define SYS_LISTEN   ZX_SYS_LISTEN
#define SYS_ACCEPT   ZX_SYS_ACCEPT
#define SYS_CONNECT  ZX_SYS_CONNECT
#define SYS_CREAT    ZX_SYS_CREAT_LEGACY
#define SYS_SPAWNVE  ZX_SYS_SPAWNVE
#define SYS_EXECVE   ZX_SYS_EXECVE
#define SYS_STAT     ZX_SYS_STAT
#define SYS_FSTAT    ZX_SYS_FSTAT
#define SYS_LSEEK    ZX_SYS_LSEEK
#define SYS_DUP      ZX_SYS_DUP
#define SYS_DUP2     ZX_SYS_DUP2
#define SYS_CHDIR    ZX_SYS_CHDIR
#define SYS_GETCWD   ZX_SYS_GETCWD
#define SYS_MKDIR    ZX_SYS_MKDIR
#define SYS_UNLINK   ZX_SYS_UNLINK
#define SYS_RMDIR    ZX_SYS_RMDIR
#define SYS_GETPPID  ZX_SYS_GETPPID
#define SYS_POLL     ZX_SYS_POLL
#define SYS_WAIT     ZX_SYS_WAIT
#define SYS_SENDTO   ZX_SYS_SENDTO
#define SYS_RECVFROM ZX_SYS_RECVFROM

/* ── Dosya tanımlayıcıları ─────────────────────────────────────────────── */
#define STDIN  0
#define STDOUT 1
#define STDERR 2
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

/* ── open() bayrakları ─────────────────────────────────────────────────── */
#define O_RDONLY    ZX_O_RDONLY
#define O_WRONLY    ZX_O_WRONLY
#define O_RDWR      ZX_O_RDWR
#define O_ACCMODE   ZX_O_ACCMODE
#define O_CREAT     ZX_O_CREAT
#define O_EXCL      ZX_O_EXCL
#define O_TRUNC     ZX_O_TRUNC
#define O_APPEND    ZX_O_APPEND
#define O_NONBLOCK  ZX_O_NONBLOCK
#define O_CLOEXEC   ZX_O_CLOEXEC

#define SEEK_SET ZX_SEEK_SET
#define SEEK_CUR ZX_SEEK_CUR
#define SEEK_END ZX_SEEK_END

#define PATH_MAX ZX_PATH_MAX

/* ---- Minimal POSIX Socket API (kernel/include/socket.h ile birebir) ---- */
#define AF_INET     2
#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define SOCK_NONBLOCK ZX_O_NONBLOCK
#define SOCK_CLOEXEC  ZX_O_CLOEXEC
#define SOL_SOCKET  1
#define SO_ERROR    4
#define MSG_DONTWAIT ZX_MSG_DONTWAIT

struct sockaddr {
    unsigned short sa_family;
    char           sa_data[14];
};

struct sockaddr_in {
    unsigned short sin_family;
    unsigned short sin_port;   /* network byte order (buyuk-endian) olmali */
    unsigned int   sin_addr;   /* network byte order (buyuk-endian) olmali */
    char           sin_zero[8];
};

/* ── Ham syscall girişleri ─────────────────────────────────────────────── */
intptr_t syscall0(intptr_t num);
intptr_t syscall1(intptr_t num, intptr_t a);
intptr_t syscall2(intptr_t num, intptr_t a, intptr_t b);
intptr_t syscall3(intptr_t num, intptr_t a, intptr_t b, intptr_t c);

/* ── errno (POSIX): hata durumunda sarmalayıcılar -1 döner ve errno'yu ayarlar */
extern __thread int errno;

/* ── Ortam (crt0 tarafından envp ile doldurulur) ───────────────────────── */
extern char **environ;

/* ── Temel POSIX fonksiyonları ─────────────────────────────────────────── */
int   write(int fd, const void *buf, int count);
int   read(int fd, void *buf, int count);
int   open(const char *path, int flags);
int   close(int fd);
int   creat(const char *path);                 /* = open(path, O_CREAT|O_WRONLY|O_TRUNC) */
int   lseek(int fd, int offset, int whence);
int   dup(int fd);
int   dup2(int oldfd, int newfd);
int   pipe(int fds[2]);
int   pipe2(int fds[2], int flags);          /* O_NONBLOCK | O_CLOEXEC */
int   unlink(const char *path);
int   mkdir(const char *path);
int   rmdir(const char *path);
int   pcm_open(void);                  /* ses çıkışı (48 kHz, 16 bit, stereo); ENOENT: aygıt yok, EBUSY: 8 program açık */
int   event_open(int history);         /* kernel olaylarını dinle (read / poll); history: son 64 olay da gelsin */
int   umount(const char *path);        /* USB belleği güvenle ayır; açık dosya varsa EBUSY */
int   rename(const char *from, const char *to);   /* hedef varsa EEXIST, başka diskse EXDEV */
int   chdir(const char *path);
char *getcwd(char *buf, int size);

int   getpid(void);
int   getppid(void);
void  yield(void);
void  sleep(int ms);
int   pread(int fd, void *buf, int count, long offset);         /* fd'nin yeri değişmez */
int   pwrite(int fd, const void *buf, int count, long offset);
int   ftruncate(int fd, long length);          /* büyüyen yer sıfırdır */
int   getrandom_all(void *buf, uint32_t len);   /* anahtar üretmeye uygun rastgele baytlar: 0 | -1 */
uint64_t uptime_ns(void);                  /* aynı sürenin hassas hâli */
int   uptime_ms(void);                     /* açılıştan beri geçen süre (10 ms çözünürlük) */
void  exit(int status) __attribute__((noreturn));
int   waitpid(int pid);                    /* eski: çocuğun çıkış kodunu döndürür */
int   wait(int *status);                   /* herhangi bir çocuk: pid döner, -1 = çocuk yok */
int   wait_pid(int pid, int *status);      /* belirli çocuk: pid döner */
int   wait_nohang(int pid, int *status);   /* beklemez: bitmiş çocuk yoksa 0 */
int   kill_pid(int pid);                   /* kendi çocuğunu sonlandırır; başkası için ZX_CAP_PROCESS */

/* Program yetkileri (ZX_CAP_*): kernel verir, program yalnızca bırakabilir */
int   sec_caps(void);
int   sec_data_dir(char *out, int size);   /* programın kendi klasörü; yoksa oluşturur. 0 | -1 */
int   sec_user(char *out, int size);       /* işlemin kullanıcısı; 0 | -1 */
int   sec_login(const char *user, int keep);   /* kimliği değiştirir (hesap.h: hesap_login). Kalan yetkiler | -1 */
int   sec_attempt(const char *user, int ok);   /* parola denemesi: beklenecek ms | -1; bkz. ZX_SEC_ATTEMPT */
int   sec_client(const char *user);            /* servis: "who" bu adı gösterir; "" = kimse */
int   sec_owner(const char *path, char out[ZX_USER_MAX]);
int   sec_drop(int caps);                  /* kalan yetkileri döndürür */

/* İşlem oluşturma: spawn = posix_spawn benzeri (yeni işlem, ebeveyn devam eder);
 * execve = çağıran işlemin görüntüsünü değiştirir (başarıda dönmez).
 * "p" sürümleri, adında '/' yoksa programı $PATH içinde arar (glibc execvp gibi). */
int   spawn(const char *path, const char **argv);                       /* environ ile */
int   spawnve(const char *path, const char **argv, char *const *envp);
int   spawnvp(const char *file, const char **argv);
int   execve(const char *path, const char **argv, char *const *envp);
int   execv(const char *path, const char **argv);
int   execvp(const char *file, const char **argv);
int   path_find(const char *file, char *out, int out_sz);   /* $PATH araması: 0 | -1 */

struct dirent;
struct dirent *readdir(int fd, int index);

/* Socket sarmalayicilari */
int socket(int domain, int type, int protocol);
int bind(int sockfd, const struct sockaddr *addr, unsigned int addrlen);
int listen(int sockfd, int backlog);
int accept(int sockfd, struct sockaddr *addr, unsigned int *addrlen);
int accept4(int sockfd, struct sockaddr *addr, unsigned int *addrlen, int flags);       /* SOCK_NONBLOCK | SOCK_CLOEXEC */
int connect(int sockfd, const struct sockaddr *addr, unsigned int addrlen);
int getsockopt(int sockfd, int level, int name, void *val, unsigned int *len);          /* yalnızca SO_ERROR */
/* Yalnızca SOCK_DGRAM. sendto: to = NULL ise connect() adresine; recvfrom: from NULL olabilir */
int sendto(int sockfd, const void *buf, int len, int flags, const struct sockaddr_in *to, unsigned int tolen);
int recvfrom(int sockfd, void *buf, int len, int flags, struct sockaddr_in *from, unsigned int *fromlen);

/* ESKİ: dosyayı oluşturur (yoksa), 0 | -1 döner. Yeni kod creat()/open(O_CREAT) kullanmalı. */
int creat_fat0(const char *path);

/* Ortam değişkenleri (libc/env.c) */
char *getenv(const char *name);
int   setenv(const char *name, const char *value, int overwrite);
int   unsetenv(const char *name);

/* errno değerini okunabilir metne çevirir */
const char *strerror(int errnum);

#endif
