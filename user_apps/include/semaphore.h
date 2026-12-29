/* =============================================================================
 * ZeruX libc — semafor (POSIX adlarıyla)
 * =============================================================================
 * Paylaşılan bellekteyse (memfd + MAP_SHARED) programlar arasında da çalışır.
 * İşlevler hatada -1 döner ve errno'yu yazar.
 */
#ifndef _USER_SEMAPHORE_H
#define _USER_SEMAPHORE_H

typedef struct { int value, waiters; } sem_t;

int sem_init(sem_t *s, int shared, unsigned value);   /* shared'e bakılmaz: hep paylaşılabilir */
int sem_wait(sem_t *s);
int sem_trywait(sem_t *s);                            /* EAGAIN: sıfır */
int sem_timedwait_ms(sem_t *s, int ms);               /* ETIMEDOUT. POSIX'teki gibi saat değil, süre alır */
int sem_post(sem_t *s);                               /* EOVERFLOW */
int sem_getvalue(sem_t *s, int *value);
int sem_destroy(sem_t *s);

#endif
