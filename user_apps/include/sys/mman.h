#ifndef _USER_SYS_MMAN_H
#define _USER_SYS_MMAN_H

#include <stddef.h>
#include <stdint.h>
#include <zerux/abi.h>

#define PROT_NONE     ZX_PROT_NONE
#define PROT_READ     ZX_PROT_READ
#define PROT_WRITE    ZX_PROT_WRITE
#define PROT_EXEC     ZX_PROT_EXEC

#define MAP_SHARED    ZX_MAP_SHARED
#define MAP_PRIVATE   ZX_MAP_PRIVATE
#define MAP_FIXED     ZX_MAP_FIXED
#define MAP_ANONYMOUS ZX_MAP_ANONYMOUS
#define MAP_ANON      ZX_MAP_ANONYMOUS
#define MAP_NORESERVE ZX_MAP_NORESERVE
#define MAP_FIXED_NOREPLACE ZX_MAP_FIXED_NOREPLACE
#define MADV_NORMAL      ZX_MADV_NORMAL
#define MADV_RANDOM      ZX_MADV_RANDOM
#define MADV_SEQUENTIAL  ZX_MADV_SEQUENTIAL
#define MADV_WILLNEED    ZX_MADV_WILLNEED
#define MADV_DONTNEED    ZX_MADV_DONTNEED
#define MADV_FREE        ZX_MADV_FREE
#define MADV_HUGEPAGE    ZX_MADV_HUGEPAGE
#define MADV_NOHUGEPAGE  ZX_MADV_NOHUGEPAGE
#define MADV_DONTDUMP    ZX_MADV_DONTDUMP
#define MADV_DODUMP      ZX_MADV_DODUMP
#define MAP_FAILED    ((void *)-1)

/* MAP_PRIVATE: boş bellek (MAP_ANONYMOUS) ya da dosyanın kopyası.
 * MAP_SHARED: yalnızca memfd_create() dosyası; diskteki dosya EOPNOTSUPP */
void *mmap(void *addr, size_t len, int prot, int flags, int fd, long offset);
int   munmap(void *addr, size_t len);
int   mprotect(void *addr, size_t len, int prot);
int   madvise(void *addr, size_t len, int advice);     /* bkz. abi.h: ZX_MADV_* */

/* Çocuk programlara fd ile geçen ortak bellek; ad yalnızca okunurluk içindir. flags: 0 */
int   memfd_create(const char *name, unsigned flags);

#endif
