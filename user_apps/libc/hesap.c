/* =============================================================================
 * ZeruX OS — Kullanıcı hesapları (bkz. hesap.h)
 * File: user_apps/libc/hesap.c
 * =============================================================================
 */
#include "hesap.h"
#include "errno.h"
#include "lang.h"
#include "sha256.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include <sys/stat.h>

#define USERS_CFG "/disk/fat0/cfg/users.cfg"
#define AUTO_CFG  "/disk/fat0/cfg/giris.cfg"
#define CONSOLE_CFG "/disk/fat0/cfg/console.cfg"
#define PASS_DIR  "/disk/fat0/cfg/parola/"
#define KEY_DIR   "/disk/fat0/cfg/anahtar/"
#define HOME_DIR  "/disk/fat0/users/"
#define ROUNDS    8192u                  /* i3'te ~20 ms, QEMU'da birkaç yüz ms */
#define ROUNDS_MAX 1000000u              /* bozuk dosya girişi kilitlemesin */
#define SALT_LEN  16

static const char *const ROL[] = { "kullanici", "yonetici", "system" };

static const char *const ROL_EN[] = { "user", "admin", "system" };

const char *hesap_rol_name(int rol) { return rol >= 0 && rol <= ROL_SYSTEM ? ROL_EN[rol] : "?"; }
const char *hesap_rol_text(int rol) { return rol >= 0 && rol <= ROL_SYSTEM ? ROL[rol] : "?"; }

int hesap_rol_of(const char *text) {
    for (int i = 0; i <= ROL_SYSTEM; i++) if (!strcmp(text, ROL[i]) || !strcmp(text, ROL_EN[i])) return i;
    return -1;
}

int hesap_caps(int rol) {
    return rol == ROL_SYSTEM ? ZX_CAP_ALL : ZX_CAP_PROCESS | ZX_CAP_UI_SYSTEM | ZX_CAP_FILES | ZX_CAP_SOUND | ZX_CAP_ACCOUNT;
}

int hesap_name_ok(const char *ad) {
    int n = 0;
    for (; ad[n]; n++) {
        int letter = ad[n] >= 'a' && ad[n] <= 'z';
        if (n >= ZX_USER_MAX - 1 || (!letter && (!n || !((ad[n] >= '0' && ad[n] <= '9') || ad[n] == '_' || ad[n] == '-')))) return 0;
    }
    return n > 0;
}

static int read_text(const char *path, char *text, int cap) {
    int fd = open(path, O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < cap - 1 && (r = read(fd, text + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    return n;
}

static int write_text(const char *path, const char *text, int n) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    int r = write(fd, text, n);
    close(fd);
    return r == n ? 0 : -1;
}

/* ── Liste ──────────────────────────────────────────────────────────────── */

int hesap_list(hesap_t *out, int max) {
    char text[HESAP_MAX * 32];
    int n = 0;
    if (max < 1) return 0;
    strcpy(out[n].ad, HESAP_SYSTEM);
    out[n++].rol = ROL_SYSTEM;
    if (read_text(USERS_CFG, text, sizeof(text)) < 0) return n;
    for (char *p = text; *p && n < max; ) {                  /* "ad tür"; anlaşılmayan satır atlanır */
        char *nl = strchr(p, '\n'), *sp;
        if (nl) *nl = '\0';
        if ((sp = strchr(p, ' ')) != 0) {
            *sp++ = '\0';
            int rol = hesap_rol_of(sp), twice = 0;
            for (int i = 0; i < n; i++) twice |= !strcmp(out[i].ad, p);
            if (hesap_name_ok(p) && !twice && (rol == ROL_KULLANICI || rol == ROL_YONETICI)) {
                strcpy(out[n].ad, p);
                out[n++].rol = rol;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return n;
}

static int save(const hesap_t *list, int n) {
    char text[HESAP_MAX * 32];
    int o = 0;
    text[0] = '\0';
    for (int i = 0; i < n; i++)
        if (list[i].rol != ROL_SYSTEM) o += snprintf(text + o, sizeof(text) - o, "%s %s\n", list[i].ad, hesap_rol_text(list[i].rol));
    return write_text(USERS_CFG, text, o);
}

static int index_of(const hesap_t *list, int n, const char *ad) {
    for (int i = 0; i < n; i++) if (!strcmp(list[i].ad, ad)) return i;
    errno = ENOENT;
    return -1;
}

int hesap_find(const char *ad, hesap_t *out) {
    hesap_t list[HESAP_MAX];
    int i = index_of(list, hesap_list(list, HESAP_MAX), ad);
    if (i >= 0) *out = list[i];
    return i < 0 ? -1 : 0;
}

static void home_path(const char *ad, const char *sub, char *out, int cap) { snprintf(out, cap, HOME_DIR "%s%s", ad, sub); }

static int home_make(const char *ad) {
    static const char *const SUB[] = { "", "/desktop", "/documents", "/downloads", "/music", "/pictures", "/videos", "/data" };
    char path[64], old[64];
    struct stat st;
    home_path(ad, "/muzik", old, sizeof(old));               /* eski sürümün klasörü: adı değişir, içi kalır */
    home_path(ad, "/music", path, sizeof(path));
    if (stat(old, &st) == 0 && stat(path, &st) < 0) rename(old, path);
    for (int i = 0; i < 8; i++) {
        home_path(ad, SUB[i], path, sizeof(path));
        if (stat(path, &st) < 0 && mkdir(path) < 0) return -1;
    }
    return 0;
}

int hesap_add(const char *ad, int rol) {
    hesap_t list[HESAP_MAX];
    int n = hesap_list(list, HESAP_MAX);
    if (!hesap_name_ok(ad) || rol < 0 || rol >= ROL_SYSTEM) { errno = EINVAL; return -1; }
    if (index_of(list, n, ad) >= 0) { errno = EEXIST; return -1; }
    if (n == HESAP_MAX) { errno = ENOSPC; return -1; }
    if (!hesap_has_password(HESAP_SYSTEM)) { errno = HESAP_ENEED; return -1; }
    /* Aynı adla silinmiş hesaptan kalan parola yeni sahibini dışarıda bırakmasın */
    if (home_make(ad) < 0 || hesap_password(ad, "") < 0) return -1;
    strcpy(list[n].ad, ad);
    list[n].rol = rol;
    return save(list, n + 1);
}

/* Değiştirilebilecek hesabın sırası: system ve oturumdaki hesap olamaz */
static int other(const char *ad, hesap_t *list, int *n) {
    hesap_t me;
    *n = hesap_list(list, HESAP_MAX);
    int i = index_of(list, *n, ad);
    if (i < 0) return -1;
    if (list[i].rol == ROL_SYSTEM) { errno = EPERM; return -1; }
    if (hesap_me(&me) == 0 && !strcmp(me.ad, ad)) { errno = EBUSY; return -1; }
    return i;
}

int hesap_remove(const char *ad) {
    hesap_t list[HESAP_MAX];
    int n, i = other(ad, list, &n);
    if (i < 0) return -1;
    for (; i < n - 1; i++) list[i] = list[i + 1];
    return save(list, n - 1) < 0 ? -1 : hesap_password(ad, "");
}

int hesap_set_rol(const char *ad, int rol) {
    hesap_t list[HESAP_MAX];
    int n, i = other(ad, list, &n);
    if (i < 0) return -1;
    if (rol < 0 || rol >= ROL_SYSTEM) { errno = EINVAL; return -1; }
    if (!(sec_caps() & ZX_CAP_USERS)) { errno = EPERM; return -1; }
    if (rol == ROL_YONETICI && !hesap_has_password(ad)) { errno = HESAP_ENEED; return -1; }
    list[i].rol = rol;
    return save(list, n);
}

/* ── Parola ─────────────────────────────────────────────────────────────── */

static int pass_path(const char *ad, char *out, int cap) {
    if (!hesap_name_ok(ad)) { errno = EINVAL; return -1; }
    snprintf(out, cap, PASS_DIR "%s", ad);
    return 0;
}

int hesap_can_see(const char *ad) {
    char me[ZX_USER_MAX];
    return (sec_caps() & ZX_CAP_USERS) || (sec_user(me, sizeof(me)) == 0 && !strcmp(me, ad));
}

int hesap_has_password(const char *ad) {
    char path[64];
    struct stat st;
    return pass_path(ad, path, sizeof(path)) == 0 && stat(path, &st) == 0;
}

static void to_hex(const uint8_t *in, int n, char *out) {
    for (int i = 0; i < n; i++) snprintf(out + i * 2, 3, "%02x", in[i]);
}

/* n baytlık onaltılık metin; sonrası boşluk ya da satır sonu olmalı. Kalanı döndürür | NULL */
static const char *from_hex(const char *p, uint8_t *out, int n) {
    for (int i = 0; i < n * 2; i++, p++) {
        int v = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 : -1;
        if (v < 0) return 0;
        out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return *p == ' ' || *p == '\n' ? p + 1 : 0;
}

int hesap_check(const char *ad, const char *parola) {
    char path[64], text[160];
    uint8_t salt[SALT_LEN], want[SHA256_LEN], got[SHA256_LEN];
    hesap_t h;
    if (hesap_find(ad, &h) < 0) return 0;
    if (!hesap_has_password(ad)) {                           /* parolasız yönetici ve ikinci hesabı olan system kapalıdır */
        hesap_t all[HESAP_MAX];
        return !parola[0] && (h.rol == ROL_KULLANICI || (h.rol == ROL_SYSTEM && hesap_list(all, HESAP_MAX) == 1));
    }
    if (pass_path(ad, path, sizeof(path)) < 0 || read_text(path, text, sizeof(text)) < 0 || strncmp(text, "1 ", 2)) return 0;
    uint32_t rounds = (uint32_t)atoi(text + 2);
    const char *p = strchr(text + 2, ' ');                   /* bozuk dosya: hiçbir parola kabul edilmez */
    if (!p || !rounds || rounds > ROUNDS_MAX || !(p = from_hex(p + 1, salt, SALT_LEN)) || !from_hex(p, want, SHA256_LEN)) return 0;
    pbkdf2_sha256(parola, salt, SALT_LEN, rounds, got);
    int diff = 0;
    for (int i = 0; i < SHA256_LEN; i++) diff |= want[i] ^ got[i];
    return diff == 0;
}

int hesap_password(const char *ad, const char *parola) {
    char path[64], text[160], salt_hex[SALT_LEN * 2 + 1], hash_hex[SHA256_LEN * 2 + 1];
    uint8_t salt[SALT_LEN], hash[SHA256_LEN];
    if (pass_path(ad, path, sizeof(path)) < 0) return -1;
    if (!parola[0]) {
        hesap_t h, all[HESAP_MAX];
        if (!hesap_has_password(ad)) return 0;
        if (hesap_find(ad, &h) == 0 && (h.rol == ROL_YONETICI || (h.rol == ROL_SYSTEM && hesap_list(all, HESAP_MAX) > 1))) { errno = HESAP_EKEEP; return -1; }
        return unlink(path);
    }
    if (strlen(parola) >= HESAP_PASS_MAX) { errno = EINVAL; return -1; }
    if (getrandom_all(salt, SALT_LEN) < 0) return -1;
    pbkdf2_sha256(parola, salt, SALT_LEN, ROUNDS, hash);
    to_hex(salt, SALT_LEN, salt_hex);
    to_hex(hash, SHA256_LEN, hash_hex);
    return write_text(path, text, snprintf(text, sizeof(text), "1 %u %s %s\n", ROUNDS, salt_hex, hash_hex));
}

/* Olmayan hesap da özet hesaplatır: yanıt süresi hangi adların var olduğunu söylemesin */
static int refuse(const char *parola) {
    static const uint8_t salt[SALT_LEN];
    uint8_t out[SHA256_LEN];
    pbkdf2_sha256(parola, salt, SALT_LEN, ROUNDS, out);
    return 0;
}

int hesap_try(const char *ad, const char *parola) {
    hesap_t h;
    if (hesap_find(ad, &h) < 0) return refuse(parola);
    int wait = sec_attempt(ad, 0);
    if (wait) return wait < 0 ? 0 : -((wait + 999) / 1000);
    if (!hesap_check(ad, parola)) return 0;
    sec_attempt(ad, 1);
    return 1;
}

int hesap_sudo(const char *input, const char **av) {
    int p[2];
    if (pipe(p) < 0) return -1;
    write(p[1], input, strlen(input));
    close(p[1]);
    int was = dup(STDIN);
    dup2(p[0], STDIN);
    close(p[0]);
    int pid = spawn("/disk/fat0/bin/sudo.elf", av), e = errno;
    if (was >= 0) { dup2(was, STDIN); close(was); }
    else close(STDIN);
    errno = e;
    return pid;
}

int hesap_password_own(const char *eski, const char *yeni) {
    char text[HESAP_PASS_MAX * 2 + 2];
    const char *av[] = { "sudo", "--parola", 0 };
    if (strlen(eski) >= HESAP_PASS_MAX || strlen(yeni) >= HESAP_PASS_MAX || strchr(eski, '\n') || strchr(yeni, '\n')) { errno = EINVAL; return -1; }
    snprintf(text, sizeof(text), "%s\n%s\n", eski, yeni);
    int st = -1, pid = hesap_sudo(text, av);
    memset(text, 0, sizeof(text));
    if (pid < 0 || wait_pid(pid, &st) != pid) return -1;
    errno = st == SUDO_WRONG ? EACCES : st == SUDO_WAIT ? EAGAIN : st == SUDO_KEEP ? HESAP_EKEEP : EPERM;
    return st == 0 ? 0 : -1;
}

int hesap_ask(const char *prompt, char out[HESAP_PASS_MAX]) {
    char c;
    int n = 0, r;
    printf("%s\033[8m", prompt);
    while ((r = read(STDIN, &c, 1)) == 1 && c != '\n') if (n < HESAP_PASS_MAX) out[n++] = c;
    printf("\033[28m\n");
    if (n >= HESAP_PASS_MAX) printf(tr("A password can have %d characters at most.\n"), HESAP_PASS_MAX - 1);
    if (r != 1 || n >= HESAP_PASS_MAX) return -1;
    out[n] = '\0';
    return n;
}

int hesap_direct(const char *ad) {
    hesap_t list[HESAP_MAX];
    int n = strcmp(ad, HESAP_SYSTEM) ? 0 : hesap_list(list, HESAP_MAX);
    for (int i = 0; i < n; i++) if (list[i].rol == ROL_YONETICI && hesap_has_password(list[i].ad)) return 0;
    return 1;
}

int hesap_remote(const char *ad, const char *parola) {
    hesap_t h;
    if (hesap_find(ad, &h) < 0 || !hesap_has_password(ad) || !hesap_direct(ad)) return refuse(parola);
    int r = hesap_try(ad, parola);
    return r < 0 ? refuse(parola) : r;                       /* "bekleyin" demek de hesabın var olduğunu söylerdi */
}

int hesap_nonce(char out[HESAP_NONCE]) {
    uint8_t raw[(HESAP_NONCE - 1) / 2];
    if (getrandom_all(raw, sizeof(raw)) < 0) return -1;
    to_hex(raw, sizeof(raw), out);
    return 0;
}

static int read_key(const char *ad, uint8_t key[SHA256_LEN]) {
    char path[64], text[80];
    if (!hesap_name_ok(ad)) return -1;
    snprintf(path, sizeof(path), KEY_DIR "%s", ad);
    return read_text(path, text, sizeof(text)) > 0 && from_hex(text, key, SHA256_LEN) ? 0 : -1;
}

int hesap_key(const char *ad, const char *nonce, const char *answer) {
    char text[ZX_USER_MAX + HESAP_NONCE + 16], got[SHA256_LEN * 2 + 1];
    uint8_t key[SHA256_LEN], mac[SHA256_LEN];
    hesap_t h;
    if (hesap_find(ad, &h) < 0 || !hesap_direct(ad) || read_key(ad, key) < 0 || strlen(answer) != SHA256_LEN * 2) return 0;
    int n = snprintf(text, sizeof(text), "zerux-telnet:%s:%s", ad, nonce), diff = 0;
    hmac_sha256(key, sizeof(key), text, (uint32_t)n, mac);
    to_hex(mac, SHA256_LEN, got);
    memset(key, 0, sizeof(key));
    for (int i = 0; i < SHA256_LEN * 2; i++) diff |= got[i] ^ answer[i];
    return diff == 0;
}

int hesap_remote_ready(int admin) {
    hesap_t list[HESAP_MAX];
    uint8_t key[SHA256_LEN];
    int n = hesap_list(list, HESAP_MAX), ready = 0;
    for (int i = 0; i < n; i++) ready |= (!admin || list[i].rol != ROL_KULLANICI) && (hesap_has_password(list[i].ad) || (!admin && read_key(list[i].ad, key) == 0));      /* anahtar yalnızca telnet içindir */
    return ready;
}

int hesap_auto(char ad[ZX_USER_MAX]) {
    char text[64];
    hesap_t h;
    if (read_text(AUTO_CFG, text, sizeof(text)) < 0 || strncmp(text, "OTOMATIK=", 9)) return -1;
    int n = 0;
    for (const char *p = text + 9; *p > ' ' && n < ZX_USER_MAX - 1; ) ad[n++] = *p++;
    ad[n] = '\0';
    return hesap_find(ad, &h);                               /* silinmiş hesap otomatik açılmaz */
}

int hesap_set_auto(const char *ad) {
    char text[40];
    hesap_t h;
    if (ad[0] && hesap_find(ad, &h) < 0) return -1;
    return write_text(AUTO_CFG, text, snprintf(text, sizeof(text), "OTOMATIK=%s\n", ad));
}

/* ── Seri konsol ────────────────────────────────────────────────────────── */

int console_lock(void) {
    char text[64];
    struct stat st;
    if (stat(CONSOLE_CFG, &st) < 0) return errno == ENOENT ? 0 : -1;
    return read_text(CONSOLE_CFG, text, sizeof(text)) < 0 ? -1 : !strncmp(text, "LOCK=1", 6);
}

int console_lock_set(int on) {
    if (!(sec_caps() & ZX_CAP_USERS)) { errno = EPERM; return -1; }
    if (on && !hesap_has_password(HESAP_SYSTEM)) { errno = HESAP_ENEED; return -1; }
    return write_text(CONSOLE_CFG, on ? "LOCK=1\n" : "LOCK=0\n", 7);
}

/* ── Oturum ─────────────────────────────────────────────────────────────── */

int hesap_me(hesap_t *out) {
    char ad[ZX_USER_MAX];
    return sec_user(ad, sizeof(ad)) < 0 ? -1 : hesap_find(ad, out);
}

int hesap_login(const char *ad) {
    hesap_t h;
    char home[64];
    if (hesap_find(ad, &h) < 0 || home_make(ad) < 0 || sec_login(ad, hesap_caps(h.rol)) < 0) return -1;
    home_path(ad, "", home, sizeof(home));
    setenv("HOME", home, 1);
    setenv("USER", ad, 1);
    setenv("TMPDIR", strcmp(ad, HESAP_SYSTEM) ? home : "/disk/fat0/var", 1);
    return 0;
}
