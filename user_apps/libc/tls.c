/* =============================================================================
 * ZeruX libc — thread'e özel bellek (TLS) ve kilit
 * =============================================================================
 * Bellekte: [__thread değişkenleri][struct pthread]; FS (64 bit) / GS (32 bit) tabanı
 * yapıyı gösterir. İlk thread'in alanını linker.ld ayırır, ötekilerinki yığınlarının üstündedir.
 */
#include "syscall.h"
#include "string.h"
#include <pthread.h>

extern char __tls_start[], __tls_end[], __tls_main[];

_Static_assert(sizeof(struct pthread) <= 512, "linker.ld: __tls_main");

struct pthread *__tls_init(void *area) {
    size_t n = (size_t)(__tls_end - __tls_start);
    struct pthread *t = (struct pthread *)((char *)area + n);
    memcpy(area, __tls_start, n);
    t->self = t;
    return t;
}

/* crt0, main'den önce çağırır */
void __tls_setup(void) { syscall2(ZX_SYS_THREAD, ZX_THREAD_TLS, (intptr_t)__tls_init(__tls_main)); }

int futex_wait(volatile int *p, int val, int ms) {
    struct zx_futex f = { (uintptr_t)p, ZX_FUTEX_WAIT, (uint32_t)val, ms, 0xFFFFFFFFu };
    return (int)syscall1(ZX_SYS_FUTEX, (intptr_t)&f);
}

int futex_wake(volatile int *p, int count) {
    struct zx_futex f = { (uintptr_t)p, ZX_FUTEX_WAKE, (uint32_t)count, 0, 0xFFFFFFFFu };
    return (int)syscall1(ZX_SYS_FUTEX, (intptr_t)&f);
}

/* 0: boş, 1: tutuluyor, 2: tutuluyor ve bekleyen olabilir. Çekişme yoksa kernel'e girilmez */
void __lock(int *p) {
    int c = __sync_val_compare_and_swap(p, 0, 1);
    if (!c) return;
    while (__atomic_exchange_n(p, 2, __ATOMIC_ACQUIRE)) futex_wait(p, 2, -1);
}

void __unlock(int *p) {
    if (__atomic_exchange_n(p, 0, __ATOMIC_RELEASE) == 2) futex_wake(p, 1);
}
