/* =============================================================================
 * ZeruX OS — Sistem Ortam Değişkenleri (kernel tarafı)
 * File: kernel/task/kenv.c
 * =============================================================================
 * Ayrıntı için kenv.h'ye bakın. Tablo ilk erişimde varsayılanlarla dolar.
 */

#include "kenv.h"
#include "zerux/abi.h"

static char g_kenv[KENV_MAX_VARS][KENV_ENTRY_MAX];
static int  g_kenv_count = 0;
static int  g_kenv_ready = 0;

static uint32_t ke_strlen(const char *s) { uint32_t n = 0; while (s && s[n]) n++; return n; }

/* entry "AD=..." ile name eşleşiyor mu */
static int ke_match(const char *entry, const char *name) {
    uint32_t i = 0;
    while (name[i] && entry[i] == name[i]) i++;
    return name[i] == '\0' && entry[i] == '=';
}

static int ke_valid_name(const char *name) {
    if (!name || !name[0]) return 0;
    for (uint32_t i = 0; name[i]; i++) {
        char c = name[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
                 (i > 0 && c >= '0' && c <= '9');
        if (!ok) return 0;
    }
    return 1;
}

static int ke_find(const char *name) {
    for (int i = 0; i < g_kenv_count; i++) {
        if (ke_match(g_kenv[i], name)) return i;
    }
    return -1;
}

static int ke_set_raw(const char *name, const char *value) {
    uint32_t nl = ke_strlen(name), vl = ke_strlen(value);
    if (nl + 1 + vl + 1 > KENV_ENTRY_MAX) return -ZX_E2BIG;

    int idx = ke_find(name);
    if (idx < 0) {
        if (g_kenv_count >= KENV_MAX_VARS) return -ZX_ENOMEM;
        idx = g_kenv_count++;
    }
    char *e = g_kenv[idx];
    uint32_t o = 0;
    for (uint32_t i = 0; i < nl; i++) e[o++] = name[i];
    e[o++] = '=';
    for (uint32_t i = 0; i < vl; i++) e[o++] = value[i];
    e[o] = '\0';
    return 0;
}

static void ke_ensure(void) {
    if (g_kenv_ready) return;
    g_kenv_ready = 1;
    /* Varsayılan sistem ortamı (Linux: /etc/environment + login) */
    ke_set_raw("PATH",   "/disk/fat0/bin");
    ke_set_raw("HOME",   KENV_HOME);
    ke_set_raw("TMPDIR", "/disk/fat0/var");
    ke_set_raw("USER",   KENV_USER);
    ke_set_raw("TERM",   "zerux");
    ke_set_raw("OS",     "ZeruX");
}

const char *kenv_get(const char *name) {
    ke_ensure();
    if (!name) return 0;
    int idx = ke_find(name);
    if (idx < 0) return 0;
    return g_kenv[idx] + ke_strlen(name) + 1;
}

int kenv_set(const char *name, const char *value) {
    ke_ensure();
    if (!ke_valid_name(name)) return -ZX_EINVAL;
    return ke_set_raw(name, value ? value : "");
}

int kenv_unset(const char *name) {
    ke_ensure();
    if (!name) return -ZX_EINVAL;
    int idx = ke_find(name);
    if (idx < 0) return -ZX_ENOENT;
    for (int i = idx; i < g_kenv_count - 1; i++) {
        uint32_t k = 0;
        do { g_kenv[i][k] = g_kenv[i + 1][k]; } while (g_kenv[i + 1][k++] != '\0');
    }
    g_kenv_count--;
    return 0;
}

int kenv_count(void) {
    ke_ensure();
    return g_kenv_count;
}

const char *kenv_entry(int index) {
    ke_ensure();
    if (index < 0 || index >= g_kenv_count) return 0;
    return g_kenv[index];
}
