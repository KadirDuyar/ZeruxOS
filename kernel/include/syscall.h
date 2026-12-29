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

/* kstrlen: Freestanding string length (no libc) */
static inline uint32_t kstrlen(const char *s) {
    uint32_t len = 0;
    while (s && s[len]) len++;
    return len;
}

#endif /* SYSCALL_H */
