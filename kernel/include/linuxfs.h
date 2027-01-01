/* =============================================================================
 * ZeruX OS — Linux programlarının gördüğü /proc ve /dev
 * File: kernel/include/linuxfs.h
 * =============================================================================
 * Yollar programın yazdığı gibidir ("/proc/self/maps"); tam olmalıdır, sadeleştirmeyi bu modül
 * yapar. ZeruX programları burayı görmez: onların dosyaları /live ve /wire'dadır.
 *
 * linuxfs_owns() olumluysa yol diskte aranmaz. Sıra: önce linuxfs_readlink() (bağsa hedefle baştan;
 * hedefi yol olmayan açık dosya için linuxfs_fd() ve dup), sonra linuxfs_open() ya da linuxfs_lookup().
 * "self" ve "/dev/fd" bağdır ama yolun ortasında da sonunda da izlenir; öteki bağlar izlenmez (-ZX_ELOOP).
 *
 * Görünen işlemler çağıranın kullanıcısınınkilerdir; kernel thread'i hiçbirini görmez.
 */
#ifndef LINUXFS_H
#define LINUXFS_H

#include "vfs.h"
#include "zerux/abi.h"

#define LINUXFS_ROOT    "/linux"     /* Linux programının kökü; gösterilen yollardan çıkarılır */
#define LINUXFS_UID     1000u
#define LINUXFS_RELEASE "6.1.0"      /* uname() ile aynı olmalı */

int         linuxfs_owns(const char *path);          /* /proc ya da /dev altında mı */

/* Metin dosyasının içeriği burada bir kez üretilir, kapanana dek değişmez.
 * kernel fd'si | -errno. Bayraklar ZX_O_*; yeni dosya yalnızca /dev/shm'de açılır */
int32_t     linuxfs_open(const char *path, uint32_t flags);

/* Açmadan bakmak için. Düğüm çağıranındır: linuxfs_release() ile ya da vfs_alloc_fd() + vfs_close() ile
 * bırakılır. finddir()'in verdiği de böyledir. NULL: nedeni vfs_lookup_error() */
vfs_node_t *linuxfs_lookup(const char *path);
void        linuxfs_release(vfs_node_t *n);

/* Bağın hedefi, '\0' ile biter. Uzunluğu | -ZX_EINVAL: bağ değil | -ZX_ENOENT: yok ya da açık dosyanın yolu bilinmiyor */
int         linuxfs_readlink(const char *path, char out[ZX_PATH_MAX]);
int         linuxfs_fd(const char *path);            /* yol çağıranın açık dosyasıysa numarası | -1 */
int         linuxfs_unlink(const char *path);        /* 0 | -errno */

/* rdev: aygıt numarası (büyük << 8 | küçük), aygıt değilse 0. 0 | -1: düğüm bu modülün değil */
int         linuxfs_stat(const vfs_node_t *n, struct zx_stat *st, uint32_t *uid, uint32_t *rdev);

extern uint32_t g_linuxfs_shm_pages;                 /* /dev/shm'de kullanıcı başına sayfa; 0: RAM'in dörtte biri. Test küçültür */
#define LINUXFS_SHM_FILES 1024u                      /* kullanıcı başına dosya */

#endif /* LINUXFS_H */
