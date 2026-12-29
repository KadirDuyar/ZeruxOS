/* =============================================================================
 * ZeruX libc — thread'ler (POSIX adlarıyla)
 * =============================================================================
 * İşlevler hata numarasını döndürür, errno'ya yazmaz. Bir işlemin thread'leri bellek,
 * dosyalar ve çalışma dizinini paylaşır; exit() ya da programı düşüren hata hepsini bitirir.
 * execve yalnızca ilk thread'den çağrılabilir. setenv ve penceresi olan kütüphaneler
 * (zui) aynı anda birden çok thread'den kullanılmamalıdır; malloc, printf ve tr() kullanılabilir.
 */
#ifndef _USER_PTHREAD_H
#define _USER_PTHREAD_H

#include <stddef.h>
#include <stdint.h>

#define PTHREAD_KEYS_MAX  32
#define PTHREAD_STACK     (256u * 1024u)          /* dokundukça RAM harcar; altında koruma sayfası var */

typedef struct pthread *pthread_t;
typedef struct { size_t stack; int detached; } pthread_attr_t;
typedef struct { int lock, recursive, count; pthread_t owner; } pthread_mutex_t;
typedef struct { int seq; } pthread_cond_t;
typedef struct { pthread_mutex_t m; pthread_cond_t free; int users; } pthread_rwlock_t;   /* users: okuyan sayısı, -1: yazan var */
typedef int pthread_once_t;
typedef int pthread_key_t;

#define PTHREAD_MUTEX_INITIALIZER           { 0, 0, 0, 0 }
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER { 0, 1, 0, 0 }
#define PTHREAD_COND_INITIALIZER            { 0 }
#define PTHREAD_RWLOCK_INITIALIZER          { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0 }
#define PTHREAD_ONCE_INIT                   0

/* attr 0 ya da alanları doldurulmuş yapı (stack 0: PTHREAD_STACK) */
int       pthread_create(pthread_t *out, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);
int       pthread_join(pthread_t t, void **ret);
int       pthread_detach(pthread_t t);
void      pthread_exit(void *ret) __attribute__((noreturn));
pthread_t pthread_self(void);

int pthread_mutex_lock(pthread_mutex_t *m);
int pthread_mutex_trylock(pthread_mutex_t *m);    /* EBUSY: başkasında */
int pthread_mutex_unlock(pthread_mutex_t *m);     /* recursive olanda EPERM: çağıranın değil */

/* Sahte uyanma olabilir: koşul döngüde sınanır */
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int pthread_cond_timedwait_ms(pthread_cond_t *c, pthread_mutex_t *m, int ms);   /* ETIMEDOUT. POSIX'teki gibi saat değil, süre alır */
int pthread_cond_signal(pthread_cond_t *c);
int pthread_cond_broadcast(pthread_cond_t *c);

/* Okuyanlar birlikte girer, yazan tek başına. Okuyan öncelidir: aynı thread iç içe okuyabilir */
int pthread_rwlock_rdlock(pthread_rwlock_t *l);
int pthread_rwlock_wrlock(pthread_rwlock_t *l);
int pthread_rwlock_tryrdlock(pthread_rwlock_t *l);   /* EBUSY */
int pthread_rwlock_trywrlock(pthread_rwlock_t *l);   /* EBUSY */
int pthread_rwlock_unlock(pthread_rwlock_t *l);

int   pthread_once(pthread_once_t *once, void (*fn)(void));
int   pthread_key_create(pthread_key_t *key, void (*destroy)(void *));
int   pthread_setspecific(pthread_key_t key, const void *value);
void *pthread_getspecific(pthread_key_t key);

int gettid(void);

/* ── libc'nin kendi kullandıkları (libc/tls.c) ── */
struct pthread {
    struct pthread *self;                          /* ilk alan: derleyici __thread adresini fs:0 / gs:0'dan hesaplar */
    volatile int    tid;                           /* thread bitince kernel sıfırlar ve bekleyeni uyandırır */
    volatile int    state;
    void         *(*fn)(void *);
    void           *arg, *ret;
    void           *map;
    size_t          map_len;
    void           *key[PTHREAD_KEYS_MAX];
};
struct pthread *__tls_init(void *area);
int  futex_wait(volatile int *p, int val, int ms); /* 0 | -errno; ms <0 süresiz */
int  futex_wake(volatile int *p, int count);
void __lock(int *p);
void __unlock(int *p);

#endif
