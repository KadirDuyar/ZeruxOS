/* =============================================================================
 * ZeruX OS — Shell Command Line Parser & Formatter
 * File: kernel/shell/shell_parser.c
 * =============================================================================
 */

#include "shell_cmd.h"
#include "serial.h"
#include "libc.h"
#include "kenv.h"
#include <stdarg.h>

/* Central command line tokenizer:
 * Splits input string into words separated by spaces/tabs.
 * Handles quoted arguments ("hello world").
 * Fills argv array and sets argc.
 */
int shell_tokenize(const char *cmdline, int *argc, char **argv, char *buf, uint32_t buf_sz) {
    if (!cmdline || !argc || !argv || !buf || buf_sz == 0) return -1;

    *argc = 0;
    argv[0] = NULL;

    /* Copy cmdline into working buffer, expanding $NAME / ${NAME} from the
     * system environment (kenv). "$$" yields a literal '$'. */
    uint32_t len = 0;
    for (uint32_t i = 0; cmdline[i] && len < buf_sz - 1; ) {
        if (cmdline[i] != '$') {
            buf[len++] = cmdline[i++];
            continue;
        }
        if (cmdline[i + 1] == '$') {
            buf[len++] = '$';
            i += 2;
            continue;
        }
        uint32_t j = i + 1;
        int braced = 0;
        if (cmdline[j] == '{') { braced = 1; j++; }
        char name[64];
        uint32_t n = 0;
        while (n < sizeof(name) - 1 &&
               ((cmdline[j] >= 'A' && cmdline[j] <= 'Z') || (cmdline[j] >= 'a' && cmdline[j] <= 'z') ||
                (cmdline[j] >= '0' && cmdline[j] <= '9') || cmdline[j] == '_')) {
            name[n++] = cmdline[j++];
        }
        name[n] = '\0';
        if (braced) {
            if (cmdline[j] != '}') { buf[len++] = cmdline[i++]; continue; }  /* bozuk: olduğu gibi */
            j++;
        }
        if (n == 0) { buf[len++] = cmdline[i++]; continue; }               /* tek başına '$' */
        const char *val = kenv_get(name);
        for (uint32_t k = 0; val && val[k] && len < buf_sz - 1; k++) buf[len++] = val[k];
        i = j;
    }
    buf[len] = '\0';

    char *p = buf;
    int count = 0;

    while (*p && count < SHELL_MAX_ARGS - 1) {
        /* Skip leading whitespace */
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            *p++ = '\0';
        }
        if (*p == '\0') break;

        /* Check for quotes */
        if (*p == '"') {
            p++; /* Skip opening quote */
            argv[count++] = p;
            while (*p && *p != '"') p++;
            if (*p == '"') {
                *p++ = '\0'; /* Terminate quoted string */
            }
        } else {
            argv[count++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        }
    }

    argv[count] = NULL;
    *argc = count;
    return (count > 0) ? 0 : -1;
}

/* Output helper:
 * If out_buf is NULL, prints directly to serial_printf.
 * If out_buf is provided, appends formatted string into out_buf (up to out_max).
 */
/* v'yi base tabanında, en az width karakter olacak biçimde yazar */
static char *put_num(char *p, char *end, uint32_t v, uint32_t base, bool upper, bool neg, int width, char pad) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[12];
    int n = 0;
    do { tmp[n++] = digits[v % base]; v /= base; } while (v);
    int fill = width - n - (neg ? 1 : 0);
    if (neg && pad == '0' && p < end) *p++ = '-';
    while (fill-- > 0 && p < end) *p++ = pad;
    if (neg && pad != '0' && p < end) *p++ = '-';
    while (n > 0 && p < end) *p++ = tmp[--n];
    return p;
}

/* Biçimler: %s %d %i %u %x %X %c %%  + isteğe bağlı dolgu/genişlik (%02x, %5u) */
void cmd_printf(char *out_buf, uint32_t out_max, const char *fmt, ...) {
    char temp[1024];
    va_list args;
    va_start(args, fmt);

    char *ptr = temp;
    char *end = temp + sizeof(temp) - 1;

    while (*fmt && ptr < end) {
        if (*fmt != '%') { *ptr++ = *fmt++; continue; }
        fmt++;
        char pad = ' ';
        int width = 0;
        bool left = false;                      /* %-12s: sola yasla */
        if (*fmt == '-') { left = true; fmt++; }
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9' && width < 100) width = width * 10 + (*fmt++ - '0');

        switch (*fmt) {
            case 's': {
                const char *s = va_arg(args, const char *);
                if (!s) s = "(null)";
                int len = 0;
                while (s[len]) len++;
                for (int i = len; !left && i < width && ptr < end; i++) *ptr++ = ' ';
                while (*s && ptr < end) *ptr++ = *s++;
                for (int i = len; left && i < width && ptr < end; i++) *ptr++ = ' ';
                break;
            }
            case 'd':
            case 'i': {
                int d = va_arg(args, int);
                ptr = put_num(ptr, end, d < 0 ? 0u - (uint32_t)d : (uint32_t)d, 10, false, d < 0, width, pad);
                break;
            }
            case 'u': ptr = put_num(ptr, end, va_arg(args, uint32_t), 10, false, false, width, pad); break;
            case 'x':
            case 'X': ptr = put_num(ptr, end, va_arg(args, uint32_t), 16, *fmt == 'X', false, width, pad); break;
            case 'c': *ptr++ = (char)va_arg(args, int); break;
            case '%': *ptr++ = '%'; break;
            case '\0': continue;            /* dize '%' ile bitti */
            default: break;
        }
        fmt++;
    }
    *ptr = '\0';
    va_end(args);

    if (out_buf && out_max > 0) {
        /* Append to out_buf */
        uint32_t cur_len = 0;
        while (out_buf[cur_len] && cur_len < out_max - 1) cur_len++;

        uint32_t src_idx = 0;
        while (temp[src_idx] && cur_len < out_max - 1) {
            out_buf[cur_len++] = temp[src_idx++];
        }
        out_buf[cur_len] = '\0';
    } else {
        /* Direct output to serial terminal */
        serial_printf("%s", temp);
    }
}
