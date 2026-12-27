#ifndef _USER_SYS_STAT_H
#define _USER_SYS_STAT_H

#include <stdint.h>
#include <zerux/abi.h>

/* Düzen struct zx_stat ile birebir aynıdır (include/zerux/abi.h). */
struct stat {
    uint32_t st_ino;
    uint32_t st_mode;
    uint32_t st_size;
    uint32_t st_nlink;
};

#define S_IFMT   ZX_S_IFMT
#define S_IFSOCK ZX_S_IFSOCK
#define S_IFREG  ZX_S_IFREG
#define S_IFBLK  ZX_S_IFBLK
#define S_IFDIR  ZX_S_IFDIR
#define S_IFCHR  ZX_S_IFCHR
#define S_IFIFO  ZX_S_IFIFO

#define S_ISDIR(m)  (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m)  (((m) & S_IFMT) == S_IFREG)
#define S_ISCHR(m)  (((m) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)

int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);

#endif
