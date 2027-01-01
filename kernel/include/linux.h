/* =============================================================================
 * ZeruX OS — Linux programları (kernel/arch/x86_64/linux.c)
 * =============================================================================
 */
#ifndef LINUX_H
#define LINUX_H

#include <stdint.h>
#include "isr.h"
#include "task.h"

#define LINUX_ROOT "/linux"              /* Linux programının gördüğü "/" */
#define LINUX_UID  1000u                 /* kendini sıradan kullanıcı sanar: ZeruX'ta da yetkisi yoktur */

void linux_syscall(registers_t *regs);   /* syscall komutu (entry_asm.asm) */

/* ── Sinyaller (kernel/arch/x86_64/signal.c) ────────────────────────────── */
#define LINUX_NO_CALL (~0ull)
#if ARCH_LINUX
int  linux_signals_new(process_t *p, const process_t *from);     /* from: işleyicileri kopyalanır ya da NULL. 0 | -errno */
void linux_signals_exec(task_t *t);
int  linux_signal_pending(const task_t *t);                      /* bekleyen çağrı yarıda kesilmeli mi */
void linux_signal_return(registers_t *r, uint64_t call);         /* programa dönmeden önce; kesmeler kapalı */
int  linux_signal_fault(registers_t *r, uintptr_t addr);         /* işlemci hatası: 1: programın işleyicisine gidiyor */
void linux_signal_child(task_t *leader);                         /* biten işlemin babasına SIGCHLD */
void linux_signal_pipe(void);
void linux_signal_tick(void);                                    /* her zamanlayıcı vuruşunda: süresi dolan alarmlar */
void linux_signal_mask_for_call(uint64_t mask);
intptr_t linux_signal_call(uint32_t n, registers_t *r);
#else
static inline int  linux_signals_new(process_t *p, const process_t *from) { (void)p; (void)from; return 0; }
static inline void linux_signals_exec(task_t *t) { (void)t; }
static inline int  linux_signal_pending(const task_t *t) { (void)t; return 0; }
static inline void linux_signal_return(registers_t *r, uint64_t call) { (void)r; (void)call; }
static inline void linux_signal_tick(void) { }
static inline int  linux_signal_fault(registers_t *r, uintptr_t addr) { (void)r; (void)addr; return 0; }
static inline void linux_signal_child(task_t *leader) { (void)leader; }
#endif

/* İşlemci hatasının Linux sinyal numarası. Sinyalle biten Linux programının çıkış kodu -numaradır */
static inline int linux_fault_signal(uint32_t vector) {
    switch (vector) {
        case 0: case 16: case 19: return 8;      /* SIGFPE */
        case 1: case 3:           return 5;      /* SIGTRAP */
        case 6:                   return 4;      /* SIGILL */
        case 17:                  return 7;      /* SIGBUS */
        default:                  return 11;     /* SIGSEGV */
    }
}

/* CPUID 1: EDX (auxv AT_HWCAP) */
static inline uint32_t cpu_features(void) {
    uint32_t a = 1, b, c = 0, d;
    __asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return d;
}

#endif
