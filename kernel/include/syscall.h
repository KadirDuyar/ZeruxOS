/* =============================================================================
 * ZeruX OS — System Call (int 0x80) Interface & Table
 * File: kernel/include/syscall.h
 * =============================================================================
 *
 * Ring 3 (User Mode) uygulamalarının çekirdek (Ring 0) hizmetlerine güvenli
 * erişimini sağlayan `int 0x80` sistem çağrıları altyapısı.
 *
 * Calling Convention:
 *   EAX = Syscall Number
 *   EBX = Parameter 1
 *   ECX = Parameter 2
 *   EDX = Parameter 3
 *   Return value in EAX
 * =============================================================================
 */

#ifndef SYSCALL_H
#define SYSCALL_H

#include <stdint.h>
#include <stddef.h>
#include "isr.h"

/* Syscall Numaraları */
#define SYS_WRITE   1
#define SYS_GETPID  2
#define SYS_YIELD   3
#define SYS_SLEEP   4
#define SYS_EXIT    5
#define SYS_SPAWN   6
#define SYS_WAITPID 7
#define SYS_OPEN    8
#define SYS_READ    9
#define SYS_CLOSE   10
#define SYS_READDIR 11
#define SYS_PIPE    12
#define SYS_SBRK    13

#define MAX_SYSCALLS ZX_SYS_MAX

/* Public API Bildirimleri */
void syscall_init(void);
void syscall_handler_c(registers_t *regs);

/* ── Linux kapısı (linux.c) için ZeruX çağrıları ────────────────────────────
 * Hepsi 0x80 kapısındaki denetimleri ve kilitleri uygular. Kernel belleğindeki yapıyı ya da
 * çözülmüş yolu alanların adı ayrıdır; ötekiler syscall_native() ile numarasıyla çağrılır. */
struct zx_mmap; struct zx_pio; struct zx_stat; struct zx_epoll_ctl; struct zx_epoll_wait;
void     syscall_enter(void);                                    /* ilk çekirdeğe döner, kapanışta bekler */
intptr_t syscall_native(uint32_t n, uintptr_t a, uintptr_t b, uintptr_t c);
intptr_t syscall_execve(registers_t *regs, const char *path, uintptr_t argv, uintptr_t envp);      /* 0: regs yeni programın başı */
intptr_t syscall_mmap(const struct zx_mmap *m);
intptr_t syscall_mremap(uintptr_t addr, uintptr_t old, uintptr_t len, int may_move);
intptr_t syscall_pio(uintptr_t fd, const struct zx_pio *p, int write);
int      syscall_path_op(const char *path, int which);           /* 0: mkdir, 1: unlink, 2: rmdir */
int      syscall_rename(const char *from, const char *to);
int      syscall_chdir(const char *path);
intptr_t syscall_epoll_ctl(uintptr_t epfd, uintptr_t op, const struct zx_epoll_ctl *c);
intptr_t syscall_epoll_wait(uintptr_t epfd, const struct zx_epoll_wait *w);
int      syscall_poll_one(int32_t fd, int events);               /* hazır olan ZX_POLL* bitleri; beklemez */
intptr_t syscall_brk(uintptr_t end);                             /* heap'in yeni sonu | değişmediyse eskisi */
int      syscall_mprotect_image(uintptr_t addr, uintptr_t len, uint32_t prot);
int      syscall_open(const char *path, uint32_t flags);         /* path: tam ve sadeleşmiş; fd | -errno */
int      syscall_fd_give(int32_t kfd, uint32_t flags);           /* kernel fd'sini işleme verir; flags: ZX_O_CLOEXEC. fd | -errno (kapatılmış) */
int      syscall_stat(const char *path, struct zx_stat *st);
int      syscall_fstat(uintptr_t fd, struct zx_stat *st);
int      syscall_user_path(uintptr_t upath, const char *cwd, char *out);      /* programın verdiği yolu çözer */
int      syscall_user_ok(uintptr_t addr, uintptr_t len, int write);

/* kstrlen: Freestanding string length (no libc) */
static inline uint32_t kstrlen(const char *s) {
    uint32_t len = 0;
    while (s && s[len]) len++;
    return len;
}

#endif /* SYSCALL_H */
