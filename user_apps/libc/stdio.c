/* =============================================================================
 * ZeruX libc — biçimli çıktı
 * =============================================================================
 * Desteklenen: %s %d %i %u %x %X %c %p %%, genişlik (%5d), '0' dolgu (%02x),
 * '-' sola yaslama (%-10s); 'l' öneki yok sayılır.
 * printf çıktıyı tek bir write() ile gönderir (pipe/soket için verimli).
 */
#include "stdio.h"
#include "syscall.h"
#include "string.h"

typedef struct { char *buf; int cap; int len; } out_t;

static void out_ch(out_t *o, char c) {
    if (o->len < o->cap - 1) o->buf[o->len] = c;
    o->len++;
}

static void out_pad(out_t *o, const char *s, int n, int width, int left, char pad) {
    int fill = width > n ? width - n : 0;
    if (!left) while (fill-- > 0) out_ch(o, pad);
    for (int i = 0; i < n; i++) out_ch(o, s[i]);
    if (left) while (fill-- > 0) out_ch(o, ' ');
}

static int fmt_uint(char *tmp, unsigned int v, unsigned int base, int upper) {
    const char *d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char rev[12];
    int n = 0;
    do { rev[n++] = d[v % base]; v /= base; } while (v);
    for (int i = 0; i < n; i++) tmp[i] = rev[n - 1 - i];
    return n;
}

int vsnprintf(char *buf, int cap, const char *fmt, va_list ap) {
    out_t o = { buf, cap, 0 };
    char tmp[16];
    while (*fmt) {
        if (*fmt != '%') { out_ch(&o, *fmt++); continue; }
        fmt++;
        int left = 0, width = 0;
        char pad = ' ';
        if (*fmt == '-') { left = 1; fmt++; }
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') fmt++;

        switch (*fmt) {
            case 's': {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                out_pad(&o, s, strlen(s), width, left, ' ');
                break;
            }
            case 'd': case 'i': {
                int v = va_arg(ap, int);
                int n = 0;
                unsigned int u = (unsigned int)v;
                if (v < 0) { tmp[n++] = '-'; u = 0u - u; }
                n += fmt_uint(tmp + n, u, 10, 0);
                if (pad == '0' && v < 0 && !left) {     /* "-007" biçimi */
                    out_ch(&o, '-');
                    out_pad(&o, tmp + 1, n - 1, width - 1, 0, '0');
                } else {
                    out_pad(&o, tmp, n, width, left, pad);
                }
                break;
            }
            case 'u': { int n = fmt_uint(tmp, va_arg(ap, unsigned int), 10, 0); out_pad(&o, tmp, n, width, left, pad); break; }
            case 'x': { int n = fmt_uint(tmp, va_arg(ap, unsigned int), 16, 0); out_pad(&o, tmp, n, width, left, pad); break; }
            case 'X': { int n = fmt_uint(tmp, va_arg(ap, unsigned int), 16, 1); out_pad(&o, tmp, n, width, left, pad); break; }
            case 'p': {
                tmp[0] = '0'; tmp[1] = 'x';
                int n = 2 + fmt_uint(tmp + 2, (unsigned int)va_arg(ap, void *), 16, 0);
                out_pad(&o, tmp, n, width, left, ' ');
                break;
            }
            case 'c': { tmp[0] = (char)va_arg(ap, int); out_pad(&o, tmp, 1, width, left, ' '); break; }
            case '%': out_ch(&o, '%'); break;
            case '\0': fmt--; break;
            default: out_ch(&o, '%'); out_ch(&o, *fmt); break;
        }
        fmt++;
    }
    if (cap > 0) buf[o.len < cap ? o.len : cap - 1] = '\0';
    return o.len;   /* yazılmak istenen uzunluk (C99) */
}

int snprintf(char *buf, int cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return r;
}

void putchar(char c) {
    write(STDOUT, &c, 1);
}

int puts(const char *s) {
    int n = strlen(s);
    write(STDOUT, s, n);
    write(STDOUT, "\n", 1);
    return n + 1;
}

int printf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    write(STDOUT, buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
    return n;
}

int dprintf(int fd, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    write(fd, buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
    return n;
}
