#ifndef _USER_STDLIB_H
#define _USER_STDLIB_H

/* getenv/setenv/unsetenv/exit — syscall.h'te bildirilir. */
#include <stddef.h>
#include "syscall.h"
#include <errno.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1

void *malloc(size_t n);
void  free(void *p);
void *calloc(size_t count, size_t size);
void *realloc(void *p, size_t n);
void *sbrk(int increment);
void  __malloc_thread_end(void);     /* pthread_exit çağırır: thread'in elindeki boş bloklar herkese açılır */
int   atoi(const char *s);

#endif
