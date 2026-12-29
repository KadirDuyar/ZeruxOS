/* =============================================================================
 * ZeruX libc — pthread.h (yalnızca kullanan programa eklenir)
 * =============================================================================
 * Her thread tek bir mmap bölgesidir: [koruma sayfası][yığın][TLS][struct pthread].
 * Bekleyen varsa bölgeyi pthread_join, yoksa thread biterken kernel bırakır.
 */
#include "syscall.h"
#include "string.h"
#include "stdlib.h"
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/mman.h>

enum { RUNNING, DETACHED, FINISHED };

extern char __tls_start[], __tls_end[];
extern void __thread_start(void);                  /* crt0.asm: yığındaki yapıyla __thread_main'i çağırır */

static void (*g_destroy[PTHREAD_KEYS_MAX])(void *);
static int   g_keys;

pthread_t pthread_self(void) {
    pthread_t t;
#ifdef __x86_64__
    __asm__ ("mov %%fs:0, %0" : "=r"(t));
#else
    __asm__ ("mov %%gs:0, %0" : "=r"(t));
#endif
    return t;
}

int gettid(void) { return (int)syscall1(ZX_SYS_THREAD, ZX_THREAD_SELF); }

void pthread_exit(void *ret) {
    pthread_t t = pthread_self();
    for (int i = 0; i < PTHREAD_KEYS_MAX; i++) {
        void *v = t->key[i];
        t->key[i] = 0;
        if (v && g_destroy[i]) g_destroy[i](v);
    }
    __malloc_thread_end();
    t->ret = ret;
    int bare = !__sync_bool_compare_and_swap(&t->state, RUNNING, FINISHED);
    syscall3(ZX_SYS_THREAD, ZX_THREAD_EXIT, bare ? (intptr_t)t->map : 0, bare ? (intptr_t)t->map_len : 0);
    for (;;) { }
}

void __thread_main(pthread_t t) { pthread_exit(t->fn(t->arg)); }

int pthread_create(pthread_t *out, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    size_t tls = (size_t)(__tls_end - __tls_start);
    size_t len = ((attr && attr->stack ? attr->stack : PTHREAD_STACK) + tls + 512 + 2 * 4096 - 1) & ~(size_t)4095;
    int old = errno;
    char *map = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED || mprotect(map, 4096, PROT_NONE) < 0) {
        if (map != MAP_FAILED) munmap(map, len);
        errno = old;
        return EAGAIN;
    }
    char *area = map + len - 512 - tls;            /* 512 ve tls 64'ün katıdır */
    pthread_t t = __tls_init(area);
    t->fn = fn;
    t->arg = arg;
    t->map = map;
    t->map_len = len;
    t->state = attr && attr->detached ? DETACHED : RUNNING;
    uintptr_t *sp = (uintptr_t *)(area - 16);      /* 16'nın katı; __thread_start çağırırken yığın hizalı olur */
#ifdef __x86_64__
    sp--;
#endif
    *sp = (uintptr_t)t;
    if (out) *out = t;
    struct zx_thread a = { (uintptr_t)__thread_start, (uintptr_t)sp, (uintptr_t)t, (uintptr_t)&t->tid };
    int r = (int)syscall2(ZX_SYS_THREAD, ZX_THREAD_CREATE, (intptr_t)&a);
    if (r > 0) return 0;
    munmap(map, len);
    return -r;
}

int pthread_join(pthread_t t, void **ret) {
    if (t == pthread_self() || t->state == DETACHED) return EINVAL;
    for (int v; (v = t->tid) != 0; ) futex_wait(&t->tid, v, -1);
    if (ret) *ret = t->ret;
    return munmap(t->map, t->map_len) < 0 ? EINVAL : 0;
}

int pthread_detach(pthread_t t) {
    int s = __sync_val_compare_and_swap(&t->state, RUNNING, DETACHED);
    return s == FINISHED ? pthread_join(t, 0) : s == DETACHED ? EINVAL : 0;
}

/* ── Mutex ──────────────────────────────────────────────────────────────── */

int pthread_mutex_lock(pthread_mutex_t *m) {
    if (m->recursive && m->owner == pthread_self()) { m->count++; return 0; }
    __lock(&m->lock);
    if (m->recursive) { m->owner = pthread_self(); m->count = 1; }
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *m) {
    if (m->recursive && m->owner == pthread_self()) { m->count++; return 0; }
    if (!__sync_bool_compare_and_swap(&m->lock, 0, 1)) return EBUSY;
    if (m->recursive) { m->owner = pthread_self(); m->count = 1; }
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *m) {
    if (m->recursive) {
        if (m->owner != pthread_self()) return EPERM;
        if (--m->count) return 0;
        m->owner = 0;
    }
    __unlock(&m->lock);
    return 0;
}

/* ── Koşul değişkeni ────────────────────────────────────────────────────── */

int pthread_cond_timedwait_ms(pthread_cond_t *c, pthread_mutex_t *m, int ms) {
    int seq = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE), count = m->count;
    m->count = 0;                                  /* recursive olsa da tümüyle bırakılır */
    m->owner = 0;
    __unlock(&m->lock);
    int r = futex_wait(&c->seq, seq, ms);          /* arada signal geldiyse değer değişmiştir: uyumaz */
    __lock(&m->lock);
    if (m->recursive) { m->owner = pthread_self(); m->count = count; }
    return r == -ETIMEDOUT ? ETIMEDOUT : 0;
}

int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { return pthread_cond_timedwait_ms(c, m, -1); }

int pthread_cond_signal(pthread_cond_t *c) {
    __sync_fetch_and_add(&c->seq, 1);
    futex_wake(&c->seq, 1);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *c) {
    __sync_fetch_and_add(&c->seq, 1);
    futex_wake(&c->seq, 0x7FFFFFFF);
    return 0;
}

/* ── Okuma/yazma kilidi ─────────────────────────────────────────────────── */

static int rw_take(pthread_rwlock_t *l, int write, int wait) {
    int r = 0;
    pthread_mutex_lock(&l->m);
    while (write ? l->users != 0 : l->users < 0) {
        if (!wait) { r = EBUSY; break; }
        pthread_cond_wait(&l->free, &l->m);
    }
    if (!r) l->users = write ? -1 : l->users + 1;
    pthread_mutex_unlock(&l->m);
    return r;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *l)    { return rw_take(l, 0, 1); }
int pthread_rwlock_wrlock(pthread_rwlock_t *l)    { return rw_take(l, 1, 1); }
int pthread_rwlock_tryrdlock(pthread_rwlock_t *l) { return rw_take(l, 0, 0); }
int pthread_rwlock_trywrlock(pthread_rwlock_t *l) { return rw_take(l, 1, 0); }

int pthread_rwlock_unlock(pthread_rwlock_t *l) {
    pthread_mutex_lock(&l->m);
    int r = l->users ? 0 : EPERM;
    if (!r) l->users = l->users < 0 ? 0 : l->users - 1;
    if (!r && !l->users) pthread_cond_broadcast(&l->free);
    pthread_mutex_unlock(&l->m);
    return r;
}

/* ── Semafor (semaphore.h) ──────────────────────────────────────────────── */

static int sem_fail(int err) { errno = err; return -1; }

int sem_init(sem_t *s, int shared, unsigned value) {
    (void)shared;
    if (value > 0x7FFFFFFFu) return sem_fail(EINVAL);
    s->value = (int)value;
    s->waiters = 0;
    return 0;
}

int sem_trywait(sem_t *s) {
    int v = __atomic_load_n(&s->value, __ATOMIC_RELAXED);
    while (v > 0) if (__atomic_compare_exchange_n(&s->value, &v, v - 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    return sem_fail(EAGAIN);
}

int sem_timedwait_ms(sem_t *s, int ms) {
    int old = errno, end = uptime_ms() + ms;
    while (sem_trywait(s) < 0) {
        int left = ms < 0 ? -1 : end - uptime_ms();
        if (ms >= 0 && left <= 0) return sem_fail(ETIMEDOUT);
        __sync_fetch_and_add(&s->waiters, 1);          /* değere bakmadan önce: sem_post ya bunu görür ya da biz yeni değeri */
        futex_wait(&s->value, 0, left);
        __sync_fetch_and_sub(&s->waiters, 1);
    }
    errno = old;
    return 0;
}

int sem_wait(sem_t *s) { return sem_timedwait_ms(s, -1); }

int sem_post(sem_t *s) {
    int v = __atomic_load_n(&s->value, __ATOMIC_RELAXED);
    do {
        if (v == 0x7FFFFFFF) return sem_fail(EOVERFLOW);
    } while (!__atomic_compare_exchange_n(&s->value, &v, v + 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    if (__atomic_load_n(&s->waiters, __ATOMIC_SEQ_CST)) futex_wake(&s->value, 1);
    return 0;
}

int sem_getvalue(sem_t *s, int *value) { *value = __atomic_load_n(&s->value, __ATOMIC_RELAXED); return 0; }
int sem_destroy(sem_t *s) { return s->waiters ? sem_fail(EBUSY) : 0; }

/* ── Bir kez, thread'e özel değer ───────────────────────────────────────── */

/* 0: yapılmadı, 1: yapılıyor, 2: bitti */
int pthread_once(pthread_once_t *once, void (*fn)(void)) {
    int s;
    while ((s = __sync_val_compare_and_swap(once, 0, 1)) != 2) {
        if (s == 1) { futex_wait(once, 1, -1); continue; }
        fn();
        __atomic_store_n(once, 2, __ATOMIC_RELEASE);
        futex_wake(once, 0x7FFFFFFF);
        break;
    }
    return 0;
}

int pthread_key_create(pthread_key_t *key, void (*destroy)(void *)) {
    int k = __sync_fetch_and_add(&g_keys, 1);
    if (k >= PTHREAD_KEYS_MAX) { __sync_fetch_and_sub(&g_keys, 1); return EAGAIN; }
    g_destroy[k] = destroy;
    *key = k;
    return 0;
}

int pthread_setspecific(pthread_key_t key, const void *value) {
    if (key < 0 || key >= PTHREAD_KEYS_MAX) return EINVAL;
    pthread_self()->key[key] = (void *)value;
    return 0;
}

void *pthread_getspecific(pthread_key_t key) { return key < 0 || key >= PTHREAD_KEYS_MAX ? 0 : pthread_self()->key[key]; }
