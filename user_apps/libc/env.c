/* =============================================================================
 * ZeruX libc — ortam değişkenleri (environ / getenv / setenv / unsetenv)
 * =============================================================================
 * Linux'taki gibi ortam tamamen kullanıcı alanındadır: kernel başlangıçta envp'yi
 * yığına koyar, crt0 bunu `environ`a atar. Değişiklikler yalnızca bu işlemi
 * etkiler; çocuk işlemlere spawn()/execv() ile `environ` olarak aktarılır.
 *
 * Bellek: malloc olmadığı için sabit havuzlar kullanılır. İlk değişiklikte
 * environ, yazılabilir bir tabloya kopyalanır (copy-on-write).
 */
#include "syscall.h"
#include "string.h"
#include <errno.h>

#define ENV_MAX_VARS  64
#define ENV_POOL_SIZE 4096

char **environ = 0;

static char *g_env_table[ENV_MAX_VARS + 1];
static char  g_env_pool[ENV_POOL_SIZE];
static int   g_env_pool_used = 0;
static int   g_env_owned = 0;   /* environ == g_env_table mi */

static int env_name_len(const char *s) {
    int n = 0;
    while (s[n] && s[n] != '=') n++;
    return n;
}

static int env_match(const char *entry, const char *name, int nlen) {
    return env_name_len(entry) == nlen && strncmp(entry, name, nlen) == 0;
}

char *getenv(const char *name) {
    if (!environ || !name) return 0;
    int nlen = strlen(name);
    for (char **e = environ; *e; e++) {
        if (env_match(*e, name, nlen)) return *e + nlen + 1;
    }
    return 0;
}

static int env_take_ownership(void) {
    if (g_env_owned) return 0;
    int n = 0;
    if (environ) {
        while (environ[n] && n < ENV_MAX_VARS) {
            g_env_table[n] = environ[n];   /* dizeler kernel'in kurduğu yığında kalır */
            n++;
        }
    }
    g_env_table[n] = 0;
    environ = g_env_table;
    g_env_owned = 1;
    return 0;
}

int setenv(const char *name, const char *value, int overwrite) {
    if (!name || !name[0] || env_name_len(name) != strlen(name)) { errno = EINVAL; return -1; }
    if (!value) value = "";
    env_take_ownership();

    int nlen = strlen(name);
    int idx = -1, count = 0;
    for (; environ[count]; count++) {
        if (idx < 0 && env_match(environ[count], name, nlen)) idx = count;
    }
    if (idx >= 0 && !overwrite) return 0;
    if (idx < 0 && count >= ENV_MAX_VARS) { errno = ENOMEM; return -1; }

    int vlen = strlen(value);
    int need = nlen + 1 + vlen + 1;
    if (g_env_pool_used + need > ENV_POOL_SIZE) { errno = ENOMEM; return -1; }

    char *e = g_env_pool + g_env_pool_used;
    g_env_pool_used += need;
    memcpy(e, name, nlen);
    e[nlen] = '=';
    memcpy(e + nlen + 1, value, vlen);
    e[nlen + 1 + vlen] = '\0';

    if (idx >= 0) {
        environ[idx] = e;
    } else {
        environ[count] = e;
        environ[count + 1] = 0;
    }
    return 0;
}

int unsetenv(const char *name) {
    if (!name || !name[0]) { errno = EINVAL; return -1; }
    env_take_ownership();
    int nlen = strlen(name);
    int w = 0;
    for (int r = 0; environ[r]; r++) {
        if (!env_match(environ[r], name, nlen)) environ[w++] = environ[r];
    }
    environ[w] = 0;
    return 0;
}
