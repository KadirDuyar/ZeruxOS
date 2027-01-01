/* =============================================================================
 * ZeruX OS — Yerel (AF_UNIX) soketler
 * File: kernel/include/unix.h
 * =============================================================================
 * Kernel içi arayüz: tamponlar kernel'den erişilebilir, fd'ler kernel fd'sidir. Hata -ZX_E*.
 * Program belleğini, yolları (mutlak ve sec_check_path'ten geçmiş) ve fd numaralarını çağıran
 * denetler; fd'yi çağrı bitene dek tutar. iov dizisi beklerken değişmemelidir. Okuma, yazma, kapatma, poll ve epoll vfs_* ile de çalışır.
 *
 * Ad: '/' ile başlayan yol ya da ilk baytı 0 olan soyut ad (baytları olduğu gibi). İkisi de
 * kernel tablosundadır, diskte dosya açılmaz; soket kapanınca ad boşalır.
 *
 * Çağrı bekleyebilir ve görev beklerken öldürülebilir: çağıran bu sırada kmalloc ile ayrılmış
 * bir şey tutuyorsa UNIX_MSG_DONTWAIT verip poll ile kendisi beklemelidir.
 * =============================================================================
 */
#ifndef UNIX_H
#define UNIX_H

#include <stdint.h>
#include "socket.h"
#include "zerux/abi.h"

#define UNIX_MAX       1024                  /* bütün sistemde; paylar security.h'de */
#define UNIX_BUF       (128u * 1024)         /* bir soketin okunmamış verisi, başlıklar dahil */
#define UNIX_MSG_MAX   (UNIX_BUF - 4096u)    /* SEQPACKET ve DGRAM: tek mesaj */
#define UNIX_MSG_FDS   253                   /* bir mesajla geçen açık dosya */
#define UNIX_NAME_MAX  108
#define UNIX_BACKLOG   128

/* Değerler Linux'unkilerle aynıdır */
#define UNIX_MSG_PEEK      0x02
#define UNIX_MSG_CTRUNC    0x08              /* dönen: gelen fd'lerin hepsi sığmadı, kalanı kapatıldı */
#define UNIX_MSG_TRUNC     0x20              /* dönen: mesaj kesildi. Verilen: mesajın gerçek boyu döner */
#define UNIX_MSG_DONTWAIT  0x40
#define UNIX_MSG_WAITALL   0x100             /* STREAM: tampon dolana dek bekle; from ilk parçanınkidir */

typedef struct { void *base; uint32_t len; } unix_iov_t;
typedef struct { uint32_t pid; char user[ZX_USER_MAX]; } unix_cred_t;

typedef struct {
    const unix_iov_t *iov;
    uint32_t          iovcnt;
    int32_t          *fds;                   /* gönderirken: referansı çağıranda kalır. Alırken: çağıran vfs_close() eder */
    uint32_t          nfds;                  /* alırken: fds'nin yeri; dönüşte gelen sayısı */
    uint32_t          flags;                 /* alırken dönen: UNIX_MSG_TRUNC | UNIX_MSG_CTRUNC */
    uint32_t          name_len;              /* DGRAM: hedefin (0: connect ile seçilen) ya da gönderenin adı */
    char              name[UNIX_NAME_MAX];
    unix_cred_t       from;                  /* alırken dönen: gönderen */
} unix_msg_t;

/* type: SOCK_STREAM | SOCK_DGRAM | SOCK_SEQPACKET, istenirse | ZX_O_NONBLOCK */
int32_t unix_socket(int type);                                         /* kernel fd | -errno */
int     unix_socketpair(int type, int32_t out[2]);
int     unix_bind(int32_t fd, const char *name, uint32_t len);
int     unix_unlink(const char *path);                                 /* yolu boşaltır; kullanıcı yalnızca kendisininkini */
int     unix_listen(int32_t fd, int backlog);
int32_t unix_accept(int32_t fd, uint32_t flags);                       /* flags: 0 | ZX_O_NONBLOCK; kernel fd | -errno */
int     unix_connect(int32_t fd, const char *name, uint32_t len);      /* len 0: DGRAM'da bağı çözer */
int32_t unix_sendmsg(int32_t fd, const unix_msg_t *m, uint32_t flags); /* bayt | -errno; SIGPIPE'ı çağıran üretir */
int32_t unix_recvmsg(int32_t fd, unix_msg_t *m, uint32_t flags);       /* bayt | 0: karşı uç kapandı | -errno */
int     unix_shutdown(int32_t fd, int how);                            /* 0: okuma, 1: yazma, 2: ikisi */
int     unix_name(int32_t fd, int peer, char out[UNIX_NAME_MAX]);      /* uzunluk (0: adsız) | -errno */
int     unix_pass_cred(int32_t fd, int set);                           /* SO_PASSCRED; set < 0: yalnızca sorar. 0 | 1 | -errno */
int     unix_peer_cred(int32_t fd, unix_cred_t *out);                  /* bağlanırkenki karşı uç */
int     unix_error(int32_t fd);                                        /* bekleyen hata (errno) ve sıfırlar: SO_ERROR */
int     unix_type(int32_t fd);                                         /* SOCK_* | -ZX_EBADF | yerel soket değilse -ZX_EOPNOTSUPP */

#endif /* UNIX_H */
