/* Uzaktan giriş bilgileri — bkz. include/login.h */
#include "login.h"
#include "hesap.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

/* "anahtar=değer" satırının değerini kopyalar. 0 | -1 (yok, boş veya çok uzun) */
static int get_value(const char *text, const char *key, char *out, int cap) {
    int klen = strlen(key);
    for (const char *p = text; *p; ) {
        if (!strncmp(p, key, klen) && p[klen] == '=') {
            int n = 0;
            for (p += klen + 1; *p && *p != '\n' && *p != '\r'; p++) {
                if (n >= cap - 1) return -1;
                out[n++] = *p;
            }
            out[n] = '\0';
            return n > 0 ? 0 : -1;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return -1;
}

int login_load(char user[LOGIN_USER_MAX], char pass[LOGIN_PASS_MAX]) {
    char text[512];
    int fd = open(LOGIN_FILE, O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < (int)sizeof(text) - 1 && (r = read(fd, text + n, sizeof(text) - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    if (get_value(text, "user", user, LOGIN_USER_MAX) < 0) return -1;
    return get_value(text, "password", pass, LOGIN_PASS_MAX);
}

static inline unsigned int tsc_low(void) {
    unsigned int lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return lo ^ hi;
}

/* Zamanlayıcı kesmesi ile işlemci sayacı arasındaki oynamadan parola üretir.
 * Kriptografik bir üreteç değildir (kernel'de henüz yok); tahmini zor bir
 * başlangıç parolası içindir. */
static void random_password(char *out, int len) {
    static const char set[] = "abcdefghjkmnpqrstuvwxyz23456789A";      /* 32 karakter */
    unsigned int h1 = 2166136261u, h2 = 0x9E3779B9u;
    for (int i = 0; i < len; i++) {
        for (int k = 0; k < 6; k++) {
            sleep(1);
            unsigned int t = tsc_low();
            h1 = (h1 ^ t) * 16777619u;
            h2 = ((h2 << 7) | (h2 >> 25)) + (h1 ^ (t >> 11));
        }
        unsigned int v = h1 ^ (h2 >> 9);
        out[i] = set[(v ^ (v >> 15)) & 31];
    }
    out[len] = '\0';
}

int login_ensure(void) {
    char user[LOGIN_USER_MAX], pass[LOGIN_PASS_MAX];
    int fd = open(LOGIN_FILE, O_RDONLY);
    if (fd >= 0) {
        close(fd);
        return login_load(user, pass);          /* var ama bozuk: üstüne yazma, reddet */
    }
    random_password(pass, 12);
    fd = open(LOGIN_FILE, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    int n = dprintf(fd, "user=zerux\npassword=%s\n", pass);
    close(fd);
    return n > 0 && login_load(user, pass) == 0 ? 1 : -1;
}

/* Süre, ilk farklı karakterin yerini ele vermez */
static int same(const char *a, const char *b, int cap) {
    char x[LOGIN_PASS_MAX], y[LOGIN_PASS_MAX];
    int diff = strlen(a) >= cap;
    memset(x, 0, sizeof(x));
    memset(y, 0, sizeof(y));
    strncpy(x, a, cap);
    strncpy(y, b, cap);
    for (int i = 0; i < cap; i++) diff |= x[i] ^ y[i];
    return diff == 0;
}

int login_check(const char *user, const char *pass, char *who) {
    hesap_t h;
    if (hesap_find(user, &h) == 0) {
        strcpy(who, h.ad);
        return hesap_has_password(h.ad) && hesap_check(h.ad, pass);
    }
    strcpy(who, HESAP_SYSTEM);
    char u[LOGIN_USER_MAX], p[LOGIN_PASS_MAX];
    if (login_load(u, p) < 0) return 0;
    int ok_user = same(user, u, LOGIN_USER_MAX);
    int ok_pass = same(pass, p, LOGIN_PASS_MAX);
    return ok_user & ok_pass;
}
