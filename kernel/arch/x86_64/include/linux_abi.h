/* =============================================================================
 * ZeruX OS — Linux kapısının dosyaları arasında paylaşılanlar
 * =============================================================================
 */
#ifndef LINUX_ABI_H
#define LINUX_ABI_H

#include "linux.h"
#include "syscall.h"
#include "zerux/abi.h"

#define LINUX_CLOEXEC  0x80000u
#define LINUX_NONBLOCK 0x800u

/* Programın belleğine yazar, oradan okur: 0 | -EFAULT */
static inline int linux_put(uintptr_t to, const void *from, uint32_t n) {
    if (!syscall_user_ok(to, n, 1)) return -ZX_EFAULT;
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
    return 0;
}
static inline int linux_get(void *to, uintptr_t from, uint32_t n) {
    if (!syscall_user_ok(from, n, 0)) return -ZX_EFAULT;
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
    return 0;
}

const char *linux_cwd(void);                                     /* programın gördüğü çalışma klasörü */

/* ── Soketler (linux_socket.c) ──────────────────────────────────────────── */
int      linux_is_socket(uintptr_t fd);
intptr_t linux_socket_call(uint32_t n, const registers_t *r);
intptr_t linux_socket_rw(uintptr_t fd, uintptr_t iov, uintptr_t count, int write);       /* readv, writev */
intptr_t linux_socket_rw1(uintptr_t fd, uintptr_t buf, uintptr_t len, int write);        /* read, write */
int      linux_socket_waiting(uintptr_t fd);                     /* FIONREAD: okunabilecek bayt | -errno */

#endif
