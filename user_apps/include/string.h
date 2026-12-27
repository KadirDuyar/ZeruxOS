#ifndef _USER_STRING_H
#define _USER_STRING_H

#include <stdint.h>
#include <stddef.h>

int   strlen(const char *str);
int   strcmp(const char *s1, const char *s2);
int   strncmp(const char *s1, const char *s2, int n);
int   strcasecmp(const char *s1, const char *s2);
char *strcpy(char *dest, const char *src);
char *strncpy(char *dest, const char *src, int n);     /* her zaman '\0' ile biter */
char *strcat(char *dest, const char *src);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);
void *memcpy(void *dest, const void *src, size_t n);
void *memmove(void *dest, const void *src, size_t n);
void *memset(void *s, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
int   atoi(const char *s);
int   toupper(int c);
int   tolower(int c);

#endif
