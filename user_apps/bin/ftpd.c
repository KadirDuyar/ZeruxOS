/* =============================================================================
 * ZeruX OS - FTP Sunucusu (ftpd)
 * =============================================================================
 * Komutlar: USER PASS SYST TYPE PWD CWD NOOP PASV EPSV LIST NLST SIZE RETR STOR QUIT
 *
 * Kimlik dogrulama: /disk/fat0/cfg/login.cfg (telnetd ile ortak, bkz. login.h)
 * Dosya sistemi   : yalnizca /disk/fat0 kok dizini; alt dizin yok (CFG okunamaz)
 *
 * Ayni anda tek istemci: oturum bitmeden sonraki kabul edilmez. Susan istemci
 * CTRL_TIMEOUT, veri kanalini acmayan istemci DATA_TIMEOUT sonunda birakilir.
 * Veri kanali icin ftp_common.h basindaki nota bakin.
 * =============================================================================
 */
#include "stdio.h"
#include "syscall.h"
#include "string.h"
#include "dirent.h"
#include "ftp_common.h"
#include "login.h"
#include "hesap.h"
#include <poll.h>
#include <sys/stat.h>

#define LINE_BUF      256
#define XFER_BUF      2048
#define CTRL_TIMEOUT  (5 * 60 * 1000)
#define DATA_TIMEOUT  15000

static int g_data_listen;
static int g_passive;           /* istemci PASV/EPSV yolladi: veri baglantisini o acar */

/* "USER admin" -> line="USER" (buyuk harf), donus: "admin" (yoksa "") */
static char *split_cmd(char *line) {
    char *p = line;
    for (; *p && *p != ' '; p++) *p = (char)toupper(*p);
    if (*p) *p++ = '\0';
    while (*p == ' ') p++;
    return p;
}

static int readable(int fd, int timeout_ms) {
    struct pollfd pf = { fd, POLLIN, 0 };
    return poll(&pf, 1, timeout_ms) > 0;
}

static int write_full(int fd, const char *buf, int len) {
    int off = 0, w;
    while (off < len && (w = write(fd, buf + off, len - off)) > 0) off += w;
    return off == len ? 0 : -1;
}

/* Onceki, yarida kalmis bir aktarimdan kuyrukta kalan veri baglantilarini at */
static void drop_stale_data(void) {
    while (readable(g_data_listen, 0)) {
        int d = accept(g_data_listen, 0, 0);
        if (d < 0) break;
        close(d);
    }
}

/* "150" yollar ve veri baglantisini kabul eder. fd | -1 (yanit yollandi) */
static int data_open(int ctrl) {
    if (!g_passive) drop_stale_data();
    g_passive = 0;
    ftp_send_line(ctrl, "150 Veri baglantisi aciliyor");
    int d = readable(g_data_listen, DATA_TIMEOUT) ? accept(g_data_listen, 0, 0) : -1;
    if (d < 0) ftp_send_line(ctrl, "425 Veri baglantisi kurulamadi");
    return d;
}

/* Kok dizindeki sade dosya adi mi? "/AD" kabul edilir, alt dizin ve ".." edilmez. */
static const char *plain_name(const char *s) {
    if (*s == '/') s++;
    if (!*s || strchr(s, '/') || !strcmp(s, ".") || !strcmp(s, "..")) return 0;
    for (const char *p = s; *p; p++) if ((unsigned char)*p < ' ') return 0;
    return s;
}

static int is_regular(const char *path, struct stat *st) {
    return stat(path, st) == 0 && !S_ISDIR(st->st_mode);
}

/* ── Komutlar ────────────────────────────────────────────────────────── */

static void do_passive(int ctrl, int extended) {
    char line[80];
    drop_stale_data();
    if (extended) {
        snprintf(line, sizeof(line), "229 Pasif kip (|||%d|)", FTP_DATA_PORT);
    } else {
        /* PASV adres ister; kernel kendi adresini /live/netstats icinde bildirir */
        char text[320], *p;
        int fd = open("/live/netstats", O_RDONLY), n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : 0;
        if (fd >= 0) close(fd);
        text[n > 0 ? n : 0] = '\0';
        p = strstr(text, "\"ip\":\"");
        if (!p) { ftp_send_line(ctrl, "425 Yerel adres bilinmiyor, EPSV kullanin"); return; }
        p += 6;
        for (int i = 0; p[i]; i++) {
            if (p[i] == '.') p[i] = ',';
            if (p[i] == '"') { p[i] = '\0'; break; }
        }
        snprintf(line, sizeof(line), "227 Pasif kip (%s,%d,%d)", p, FTP_DATA_PORT >> 8, FTP_DATA_PORT & 255);
    }
    g_passive = 1;
    ftp_send_line(ctrl, line);
}

static void do_list(int ctrl, int names_only) {
    int fd = open("/disk/fat0", O_RDONLY);
    if (fd < 0) { ftp_send_line(ctrl, "550 Dizin acilamadi"); return; }
    int d = data_open(ctrl);
    if (d < 0) { close(fd); return; }

    struct dirent *de;
    char path[300], line[400];
    int ok = 1;
    for (int i = 0; ok && (de = readdir(fd, i)) != NULL; i++) {
        struct stat st;
        ftp_build_path(path, sizeof(path), de->name);
        int have = stat(path, &st) == 0, dir = have && S_ISDIR(st.st_mode);
        int n = names_only
            ? snprintf(line, sizeof(line), "%s\r\n", de->name)
            : snprintf(line, sizeof(line), "%s 1 zerux zerux %10u Jan 01 1980 %s\r\n",
                       dir ? "drwxr-xr-x" : "-rw-r--r--", have && !dir ? st.st_size : 0, de->name);
        if (write_full(d, line, n) < 0) ok = 0;
    }
    close(fd);
    close(d);
    ftp_send_line(ctrl, ok ? "226 Aktarim tamamlandi" : "426 Veri baglantisi koptu");
}

static void do_size(int ctrl, const char *path) {
    struct stat st;
    char line[40];
    if (!is_regular(path, &st)) { ftp_send_line(ctrl, "550 Dosya bulunamadi"); return; }
    snprintf(line, sizeof(line), "213 %u", st.st_size);
    ftp_send_line(ctrl, line);
}

static void do_retr(int ctrl, const char *path) {
    struct stat st;
    int fd = is_regular(path, &st) ? open(path, O_RDONLY) : -1;
    if (fd < 0) { ftp_send_line(ctrl, "550 Dosya bulunamadi"); return; }
    int d = data_open(ctrl);
    if (d < 0) { close(fd); return; }

    static char buf[XFER_BUF];
    int r, sent_ok = 1;
    while ((r = read(fd, buf, sizeof(buf))) > 0) {
        if (write_full(d, buf, r) < 0) { sent_ok = 0; break; }
    }
    close(fd);
    close(d);
    ftp_send_line(ctrl, !sent_ok ? "426 Veri baglantisi koptu" : r < 0 ? "451 Dosya okunamadi" : "226 Aktarim tamamlandi");
}

static void do_stor(int ctrl, const char *path) {
    /* Dosya ancak veri baglantisi kurulunca bosaltilir: baglanamayan istemci veri kaybettirmesin */
    int d = data_open(ctrl);
    if (d < 0) return;
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) { close(d); ftp_send_line(ctrl, "550 Dosya olusturulamadi"); return; }

    static char buf[XFER_BUF];
    int r = 0, disk_ok = 1, timeout = 0;
    for (;;) {
        if (!readable(d, CTRL_TIMEOUT)) { timeout = 1; break; }
        if ((r = read(d, buf, sizeof(buf))) <= 0) break;
        if (write_full(fd, buf, r) < 0) { disk_ok = 0; break; }
    }
    close(d);
    close(fd);
    ftp_send_line(ctrl, !disk_ok ? "452 Diske yazilamadi" :
                        (timeout || r < 0) ? "426 Veri baglantisi koptu" : "226 Aktarim tamamlandi");
}

/* Bir istemci oturumu: QUIT gelene, baglanti kopana ya da zaman asimina kadar */
static void handle_session(int ctrl) {
    int authed = 0;
    char user[LOGIN_USER_MAX] = "", line[LINE_BUF], path[300];
    g_passive = 0;
    ftp_send_line(ctrl, "220 ZeruX FTP Sunucusuna Hos Geldiniz");

    for (;;) {
        if (!readable(ctrl, CTRL_TIMEOUT)) { ftp_send_line(ctrl, "421 Zaman asimi"); return; }
        int n = ftp_recv_line(ctrl, line, sizeof(line));
        if (n < 0) return;
        if (n == 0) continue;
        char *arg = split_cmd(line);

        if (!strcmp(line, "USER")) {
            authed = 0;
            strncpy(user, arg, sizeof(user));
            ftp_send_line(ctrl, "331 Sifre gerekli");
        } else if (!strcmp(line, "PASS")) {
            char who[ZX_USER_MAX];
            hesap_t h;                              /* servis bütün diski açar: standart hesap giremez */
            authed = login_check(user, arg, who) && hesap_find(who, &h) == 0 && h.rol != ROL_KULLANICI;
            if (!authed) sleep(1000);               /* parola denemelerini yavaslat */
            ftp_send_line(ctrl, authed ? "230 Giris basarili" : "530 Giris basarisiz");
        } else if (!strcmp(line, "QUIT")) {
            ftp_send_line(ctrl, "221 Gorusuruz");
            return;
        } else if (!strcmp(line, "SYST")) {
            ftp_send_line(ctrl, "215 UNIX Type: L8 (ZeruX)");
        } else if (!strcmp(line, "NOOP")) {
            ftp_send_line(ctrl, "200 OK");
        } else if (!authed) {
            ftp_send_line(ctrl, "530 Once giris yapin (USER/PASS)");
        } else if (!strcmp(line, "TYPE")) {
            ftp_send_line(ctrl, "200 Tip ayarlandi (aktarim her zaman ikilidir)");
        } else if (!strcmp(line, "PWD")) {
            ftp_send_line(ctrl, "257 \"/\" guncel dizin");
        } else if (!strcmp(line, "CWD")) {
            ftp_send_line(ctrl, !strcmp(arg, "/") ? "250 Dizin degistirildi" : "550 Alt dizin desteklenmiyor (sadece /)");
        } else if (!strcmp(line, "PASV") || !strcmp(line, "EPSV")) {
            do_passive(ctrl, line[0] == 'E');
        } else if (!strcmp(line, "LIST") || !strcmp(line, "NLST")) {
            do_list(ctrl, line[0] == 'N');
            g_passive = 0;
        } else if (!strcmp(line, "RETR") || !strcmp(line, "STOR") || !strcmp(line, "SIZE")) {
            const char *name = plain_name(arg);
            if (!arg[0]) { ftp_send_line(ctrl, "501 Dosya adi gerekli"); continue; }
            if (!name)   { ftp_send_line(ctrl, "553 Gecersiz dosya adi (alt dizin desteklenmiyor)"); continue; }
            ftp_build_path(path, sizeof(path), name);
            if (line[1] == 'I') { do_size(ctrl, path); continue; }
            if (line[0] == 'R') do_retr(ctrl, path);
            else do_stor(ctrl, path);
            g_passive = 0;                          /* EPSV tek aktarim icindir, basarisiz olsa da */
        } else {
            ftp_send_line(ctrl, "502 Komut desteklenmiyor");
        }
    }
}

static int listen_on(int port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = ftp_htons((uint16_t)port);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) {
        printf("[ftpd] port %d dinlenemiyor: %s\n", port, strerror(errno));
        return -1;
    }
    return s;
}

int main(void) {
    if (login_ensure() < 0) {
        printf("[ftpd] %s okunamadi veya gecersiz; servis acilmadi\n", LOGIN_FILE);
        return 1;
    }
    int ctrl_listen = listen_on(FTP_CTRL_PORT);
    g_data_listen = listen_on(FTP_DATA_PORT);
    if (ctrl_listen < 0 || g_data_listen < 0) return 1;
    printf("[ftpd] listening on port %d, data %d (pid %d)\n", FTP_CTRL_PORT, FTP_DATA_PORT, getpid());

    for (;;) {
        int c = accept(ctrl_listen, 0, 0);
        if (c < 0) { sleep(50); continue; }
        handle_session(c);
        close(c);
    }
}
