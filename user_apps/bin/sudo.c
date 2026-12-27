/* =============================================================================
 * sudo — bir komutu system olarak çalıştırır
 * =============================================================================
 *   sudo KOMUT [...]    program (yalnızca /disk/fat0/bin içindekiler) ya da kernel komutu
 *   sudo -s             system terminali açar
 *   sudo -n KOMUT       yazı yazmadan parolayı stdin'den bir kez okur (Ayarlar uygulaması)
 *   sudo --parola       kendi parolasını değiştirir: stdin'den eski ve yeni parola (hesap_password_own)
 *
 * Sistemin tek SUID programıdır: kernel onu başlatanın yetkisiyle sınırlamaz (kernel/security). Bu yüzden
 * başlatandan gelen hiçbir şeye güvenmez: ortamı sıfırlar, fazla fd'leri kapatır, programı $PATH'te aramaz.
 * Yalnızca yönetici türündeki hesap, kendi parolasıyla kullanabilir.
 * Çıkış kodu: komutunki; 1 izin yok, 2 kullanım; --parola: SUDO_* (hesap.h)
 */
#include "errno.h"
#include "hesap.h"
#include "kctl.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include <sys/stat.h>

#define BIN_DIR "/disk/fat0/bin/"
#define TRIES   3

static int read_line(char *out) {
    char c;
    int n = 0, r;
    while ((r = read(STDIN, &c, 1)) == 1 && c != '\n') if (n < HESAP_PASS_MAX) out[n++] = c;
    if ((r != 1 && !n) || n >= HESAP_PASS_MAX) return -1;
    out[n] = '\0';
    return n;
}

static int own_password(const hesap_t *me) {
    char old[HESAP_PASS_MAX], new1[HESAP_PASS_MAX];
    if (read_line(old) < 0 || read_line(new1) < 0) return SUDO_FAILED;
    int has = hesap_has_password(me->ad);
    if (!has && me->rol == ROL_YONETICI) return SUDO_FAILED;         /* ilk parolasını system koyar */
    if (has) {
        int r = hesap_try(me->ad, old);
        if (r < 0) return SUDO_WAIT;
        if (!r) { sleep(1000); return SUDO_WRONG; }
    }
    if (hesap_password(me->ad, new1) == 0) return 0;
    return errno == HESAP_EKEEP ? SUDO_KEEP : SUDO_FAILED;
}

/* 1 = parola doğru */
static int ask(const char *ad, int quiet) {
    char prompt[48], pass[HESAP_PASS_MAX];
    snprintf(prompt, sizeof(prompt), tr("[sudo] password for %s: "), ad);
    for (int i = 0; i < (quiet ? 1 : TRIES); i++) {
        if ((quiet ? read_line(pass) : hesap_ask(prompt, pass)) < 0) return 0;
        int r = hesap_try(ad, pass);
        memset(pass, 0, sizeof(pass));
        if (r == 1) return 1;
        if (r < 0) { if (!quiet) printf(tr("sudo: too many wrong passwords; wait %d seconds\n"), -r); return 0; }
        sleep(1000);
        if (!quiet) printf(tr("Wrong password.\n"));
    }
    return 0;
}

static int run(int argc, char **argv) {
    char path[ZX_PATH_MAX];
    static char out[16384], line[256];
    struct stat st;
    if (strchr(argv[0], '/') || strlen(argv[0]) > 60) { printf(tr("sudo: only programs in %s, by name\n"), BIN_DIR); return 2; }
    for (int k = 0; k < 2; k++) {
        snprintf(path, sizeof(path), BIN_DIR "%s%s", argv[0], k ? ".elf" : "");
        if (stat(path, &st) < 0 || S_ISDIR(st.st_mode)) continue;
        execv(path, (const char **)argv);
        printf(tr("sudo: %s: cannot run: %s\n"), argv[0], strerror(errno));
        return 126;
    }
    int o = 0;
    for (int i = 0; i < argc && o < (int)sizeof(line) - 1; i++) o += snprintf(line + o, sizeof(line) - o, "%s%s", i ? " " : "", argv[i]);
    int n = o < (int)sizeof(line) - 1 ? kctl(line, out, sizeof(out)) : -1;
    if (n < 0) { printf(tr("sudo: %s: cannot run\n"), argv[0]); return 1; }
    write(STDOUT, out, n);
    return 0;
}

int main(int argc, char **argv) {
    static char *clean[] = { 0 };
    static char *shell[] = { "terminal", 0 };
    hesap_t me;
    for (int fd = 3; fd < ZX_OPEN_MAX; fd++) close(fd);
    int remote = getenv("UZAK") != 0;                       /* telnetd koyar */
    environ = clean;
    setenv("PATH", "/disk/fat0/bin", 1);
    if (hesap_me(&me) < 0) { printf(tr("sudo: account not found\n")); return 1; }
    if (argc == 2 && !strcmp(argv[1], "--parola")) return own_password(&me);

    int quiet = argc > 1 && !strcmp(argv[1], "-n");
    argc -= 1 + quiet;
    argv += 1 + quiet;
    if (argc < 1 || (argv[0][0] == '-' && strcmp(argv[0], "-s"))) { printf(tr("Usage: sudo COMMAND [...]  |  sudo -s (system terminal)\n")); return 2; }
    if (!strcmp(argv[0], "-s") || !strcmp(argv[0], "su")) {
        /* Pencere bu bilgisayarın ekranında, orada oturanın önünde açılırdı */
        if (remote) { printf(tr("sudo: no system terminal over a remote connection; use sudo COMMAND\n")); return 1; }
        argc = 1;
        argv = shell;
    }

    if (me.rol != ROL_SYSTEM) {                             /* system zaten kendi yetkisiyle çalıştırır */
        if (me.rol != ROL_YONETICI) { sleep(1000); printf(tr("sudo: %s is not an administrator; permission denied\n"), me.ad); return 1; }
        if (!hesap_has_password(me.ad)) { printf(tr("sudo: %s has no password; permission denied\n"), me.ad); return 1; }
        if (!ask(me.ad, quiet)) return 1;
        if (hesap_login(HESAP_SYSTEM) < 0) { printf(tr("sudo: cannot become system: %s\n"), strerror(errno)); return 1; }
    } else setenv("USER", HESAP_SYSTEM, 1);
    return run(argc, argv);
}
