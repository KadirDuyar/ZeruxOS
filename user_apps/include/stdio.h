#ifndef _USER_STDIO_H
#define _USER_STDIO_H

#include <stdint.h>
#include <stdarg.h>

int  printf(const char *format, ...);
int  dprintf(int fd, const char *format, ...);
int  snprintf(char *buf, int cap, const char *format, ...);
int  vsnprintf(char *buf, int cap, const char *format, va_list ap);
int  puts(const char *s);
void putchar(char c);

#endif
