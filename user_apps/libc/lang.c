/* =============================================================================
 * ZeruX OS — Arayüz dili (bkz. lang.h)
 * File: user_apps/libc/lang.c
 * =============================================================================
 * Dosya biçimi: satır başına "İngilizce<TAB>çeviri"; \n, \" ve \\ kaçışları; # açıklama.
 */
#include <pthread.h>
#include "errno.h"
#include "kctl.h"
#include "lang.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include <sys/stat.h>

#define LANG_CFG "/disk/fat0/cfg/lang.cfg"
#define LANG_DIR "/disk/fat0/cfg/lang/"
#define SLOTS    4096                    /* 2'nin kuvveti; satır sayısının en az iki katı */
#define FILE_MAX (256 * 1024)

const lang_t LANGS[] = { { "en", "English" }, { "tr", "Türkçe" }, { 0, 0 } };      /* lang-ok */

static const char **g_slot;              /* "anahtar\0çeviri\0" */
static char         g_code[4];           /* "": henüz okunmadı */

static int known(const char *code) {
    for (int i = 0; LANGS[i].code; i++) if (!strncmp(code, LANGS[i].code, 2) && (unsigned char)code[2] <= ' ') return i;
    return -1;
}

static int wanted(void) {
    char text[32];
    const char *env = getenv("LANG");
    if (env && known(env) >= 0) return known(env);
    int fd = open(LANG_CFG, O_RDONLY), n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : 0;
    if (fd >= 0) close(fd);
    text[n > 0 ? n : 0] = '\0';
    return !strncmp(text, "LANG=", 5) && known(text + 5) >= 0 ? known(text + 5) : 0;
}

/* Sıradaki biçim harfi ("%-5d" -> 'd'); biçim kalmadıysa 0 */
static char next_spec(const char **p) {
    for (; **p; (*p)++) {
        if (**p != '%') continue;
        (*p)++;
        if (**p == '%') continue;
        while (**p && !(**p >= 'a' && **p <= 'z') && !(**p >= 'A' && **p <= 'Z')) (*p)++;
        return **p ? *(*p)++ : '?';
    }
    return 0;
}

int lang_pair_ok(const char *en, const char *text) {
    char a, b;
    do { a = next_spec(&en); b = next_spec(&text); } while (a && a == b);
    return a == b;
}

static uint32_t slot_of(const char *key) {
    uint32_t h = 5381;
    while (*key) h = h * 33 + (unsigned char)*key++;
    return h & (SLOTS - 1);
}

/* p'den stop'a kadar olan metni yerinde çözer, sonuna '\0' koyar */
static void unescape(char *p, const char *stop) {
    char *o = p;
    while (p < stop) {
        if (*p == '\\' && p + 1 < stop) { p++; *o++ = *p == 'n' ? '\n' : *p; p++; }
        else *o++ = *p++;
    }
    *o = '\0';
}

static void load(const char *code) {
    char path[48] = LANG_DIR;
    struct stat st;
    strcat(path, code);
    strcat(path, ".txt");
    int fd = open(path, O_RDONLY), n = 0, r;
    if (fd < 0) return;
    char *text = fstat(fd, &st) == 0 && st.st_size < FILE_MAX ? malloc(st.st_size + 1) : 0;
    const char **slot = text ? calloc(SLOTS, sizeof(*slot)) : 0;
    while (slot && n < (int)st.st_size && (r = read(fd, text + n, (int)st.st_size - n)) > 0) n += r;
    close(fd);
    if (!slot) { free(text); return; }

    text[n] = '\0';
    int count = 0;
    for (char *l = text, *end; l && *l && count < SLOTS / 2; l = end ? end + 1 : 0) {
        char *tab = strchr(l, '\t'), *stop;
        end = strchr(l, '\n');
        stop = end ? end : l + strlen(l);
        if (*l == '#' || !tab || tab > stop) continue;
        if (stop[-1] == '\r') stop--;
        unescape(tab + 1, stop);
        unescape(l, tab);
        const char *value = tab + 1;
        /* Çeviri printf biçimi olarak da kullanılır: uymayan satır programı çökertirdi */
        if (!lang_pair_ok(l, value)) continue;
        int k = strlen(l);
        memmove(l + k + 1, value, strlen(value) + 1);
        uint32_t s = slot_of(l);
        while (slot[s]) s = (s + 1) & (SLOTS - 1);
        slot[s] = l;
        count++;
    }
    g_slot = slot;
}

const char *lang_code(void) {
    static int lock;
    if (g_code[0]) return g_code;
    __lock(&lock);
    if (!g_code[0]) {
        int e = errno;                                       /* strerror(errno) sırasında da çağrılır */
        const char *code = LANGS[wanted()].code;
        g_slot = 0;
        if (strcmp(code, LANGS[0].code)) load(code);
        strcpy(g_code, code);                                /* en son: öteki thread'ler tablo hazırken görür */
        errno = e;
    }
    __unlock(&lock);
    return g_code;
}

const char *tr(const char *en) {
    lang_code();
    if (!g_slot) return en;
    for (uint32_t s = slot_of(en); g_slot[s]; s = (s + 1) & (SLOTS - 1))
        if (!strcmp(g_slot[s], en)) return g_slot[s] + strlen(en) + 1;
    return en;
}

/* Eski tablo bırakılmaz: programın elinde ona bakan metinler olabilir */
void lang_refresh(void) {
    if (g_code[0] && strcmp(g_code, LANGS[wanted()].code)) g_code[0] = '\0';
}

int lang_set(const char *code) {
    char line[] = "LANG=xx\n";
    if (strlen(code) != 2 || known(code) < 0) { errno = EINVAL; return -1; }
    memcpy(line + 5, code, 2);
    int fd = open(LANG_CFG, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    int r = write(fd, line, sizeof(line) - 1);
    close(fd);
    if (r != (int)sizeof(line) - 1) return -1;
    char cmd[] = "paniclang xx";
    memcpy(cmd + 10, code, 2);
    kctl(cmd, 0, 0);                                         /* çökme ekranı diski okuyamaz; olmazsa sonraki açılışta öğrenir */
    return 0;
}
