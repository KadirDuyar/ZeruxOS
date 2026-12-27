#ifndef _USER_DIRENT_H
#define _USER_DIRENT_H

#include <stdint.h>
#include <zerux/abi.h>

#define VFS_MAX_NAME_LEN ZX_NAME_MAX

/* Düzen struct zx_dirent ile birebir aynıdır (include/zerux/abi.h).
 * Eski kodla uyum için alan adları name/ino olarak kalır. */
struct dirent {
    char     name[ZX_NAME_MAX];
    uint32_t ino;
};

/* index'inci girdiyi döndürür; dizin sonunda veya hatada NULL.
 * Dönen işaretçi bir sonraki çağrıya kadar geçerlidir (statik tampon). */
struct dirent *readdir(int fd, int index);

#endif
