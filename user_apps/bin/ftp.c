/* =============================================================================
 * ZeruX OS - FTP Istemcisi (ftp)
 * =============================================================================
 * Kullanim:  ftp <sunucu_ip>
 *
 *   user <ad>  /  pass <sifre>   giris
 *   ls, pwd, syst                sunucu bilgisi
 *   get <uzak> [yerel]           indir (yerel /disk/fat0'a yazilir)
 *   put <yerel> [uzak]           yukle
 *   quit                         cik
 *
 * Komutlar standart girdiden okunur; girdi biterse (EOF) QUIT yollanir, boylece
 * betikle de kullanilabilir. Cikis kodu: basarisiz komut varsa 1.
 * Veri kanali icin ftp_common.h basindaki nota bakin.
 * =============================================================================
 */
#include "stdio.h"
#include "lang.h"
#include "syscall.h"
#include "string.h"
#include "ftp_common.h"

#define LINE_BUF  256
#define XFER_BUF  2048

static uint32_t g_server;       /* ag bayt sirasi */
static int g_ctrl;
static int g_failed = 0;
static int g_lost = 0;          /* sunucu baglantiyi kapatti */

static int dial(int port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = ftp_htons((uint16_t)port);
    a.sin_addr = g_server;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) { close(s); return -1; }
    return s;
}

/* Yaniti okuyup basar. Donus: ilk rakam (1-5) | 0 = baglanti koptu */
static int reply(void) {
    char line[LINE_BUF];
    if (ftp_recv_line(g_ctrl, line, sizeof(line)) < 0) {
        printf(tr("ftp: the server closed the connection\n"));
        g_lost = 1;
        return 0;
    }
    printf("%s\n", line);
    return (line[0] >= '1' && line[0] <= '5') ? line[0] - '0' : 0;
}

static int command(const char *cmd, const char *arg) {
    char line[LINE_BUF + 8];
    snprintf(line, sizeof(line), "%s%s%s", cmd, arg[0] ? " " : "", arg);
    ftp_send_line(g_ctrl, line);
    return reply();
}

static int write_full(int fd, const char *buf, int len) {
    int off = 0, w;
    while (off < len && (w = write(fd, buf + off, len - off)) > 0) off += w;
    return off == len ? 0 : -1;
}

/* Komutu yollar, "150" gelirse veri kanalini acar. fd | -1 */
static int open_data(const char *cmd, const char *arg) {
    if (command(cmd, arg) != 1) return -1;
    int d = dial(FTP_DATA_PORT);
    if (d < 0) {
        printf(tr("ftp: cannot open the data channel\n"));
        reply();                            /* sunucunun 425 yaniti */
    }
    return d;
}

static char g_buf[XFER_BUF];

static int cmd_ls(void) {
    int d = open_data("LIST", ""), r;
    if (d < 0) return -1;
    while ((r = read(d, g_buf, sizeof(g_buf))) > 0) write(STDOUT, g_buf, r);
    close(d);
    return reply() == 2 ? 0 : -1;
}

static int cmd_get(const char *remote, const char *local) {
    char path[300];
    ftp_build_path(path, sizeof(path), local);
    int d = open_data("RETR", remote);      /* sunucuda yoksa yerel dosyaya dokunma */
    if (d < 0) return -1;
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC), r, total = 0, ok = fd >= 0;
    if (!ok) printf(tr("ftp: cannot create %s: %s\n"), path, strerror(errno));
    while (ok && (r = read(d, g_buf, sizeof(g_buf))) > 0) {
        if (write_full(fd, g_buf, r) < 0) { printf(tr("ftp: cannot write %s\n"), path); ok = 0; }
        else total += r;
    }
    close(d);
    if (fd >= 0) close(fd);
    if (reply() != 2) ok = 0;
    if (ok) printf(tr("%d bytes received\n"), total);
    return ok ? 0 : -1;
}

static int cmd_put(const char *local, const char *remote) {
    char path[300];
    ftp_build_path(path, sizeof(path), local);
    int fd = open(path, O_RDONLY);
    if (fd < 0) { printf("ftp: %s: %s\n", path, strerror(errno)); return -1; }
    int d = open_data("STOR", remote), r, total = 0, ok = 1;
    if (d < 0) { close(fd); return -1; }
    while ((r = read(fd, g_buf, sizeof(g_buf))) > 0) {
        if (write_full(d, g_buf, r) < 0) { ok = 0; break; }
        total += r;
    }
    close(fd);
    close(d);
    if (reply() != 2 || r < 0) ok = 0;
    if (ok) printf(tr("%d bytes sent\n"), total);
    return ok ? 0 : -1;
}

/* Standart girdiden bir satir; boruda birden cok satir tek read()'de gelebilir. 0 | -1 (EOF) */
static int read_cmd(char *out, int cap) {
    static char buf[LINE_BUF];
    static int len = 0, pos = 0;
    int n = 0;
    for (;;) {
        if (pos >= len) {
            pos = 0;
            len = read(STDIN, buf, sizeof(buf));
            if (len <= 0) { len = 0; out[n] = '\0'; return n > 0 ? 0 : -1; }
        }
        char c = buf[pos++];
        if (c == '\n') { out[n] = '\0'; return 0; }
        if (c != '\r' && n < cap - 1) out[n++] = c;
    }
}

static char *next_word(char *p) {
    while (*p && *p != ' ') p++;
    if (*p) *p++ = '\0';
    while (*p == ' ') p++;
    return p;
}

int main(int argc, char **argv) {
    uint32_t ip;
    if (argc != 2 || !ftp_parse_ip(argv[1], &ip)) {
        printf(tr("Usage  : ftp <server_ip>\nExample: ftp 10.0.2.15\n"));
        return 2;
    }
    g_server = ftp_htonl(ip);
    g_ctrl = dial(FTP_CTRL_PORT);
    if (g_ctrl < 0) {
        printf(tr("ftp: cannot connect to %s:%d: %s\n"), argv[1], FTP_CTRL_PORT, strerror(errno));
        return 1;
    }
    if (reply() != 2) { close(g_ctrl); return 1; }
    printf(tr("Commands: user, pass, ls, pwd, get <remote> [local], put <local> [remote], quit\n"));

    char cmd[LINE_BUF];
    while (!g_lost) {
        printf("ftp> ");
        if (read_cmd(cmd, sizeof(cmd)) < 0) { command("QUIT", ""); break; }
        char *a = next_word(cmd), *b;
        for (char *p = cmd; *p; p++) *p = (char)tolower(*p);
        int ok = 1;

        if (!cmd[0]) continue;
        else if (!strcmp(cmd, "user")) ok = command("USER", a) == 3;
        else if (!strcmp(cmd, "pass")) ok = command("PASS", a) == 2;
        else if (!strcmp(cmd, "pwd"))  ok = command("PWD", "") == 2;
        else if (!strcmp(cmd, "syst")) ok = command("SYST", "") == 2;
        else if (!strcmp(cmd, "ls") || !strcmp(cmd, "dir")) ok = cmd_ls() == 0;
        else if ((!strcmp(cmd, "get") || !strcmp(cmd, "put")) && a[0]) {
            b = next_word(a);
            if (!b[0]) b = a;
            ok = (cmd[0] == 'g' ? cmd_get(a, b) : cmd_put(a, b)) == 0;
        }
        else if (!strcmp(cmd, "quit") || !strcmp(cmd, "exit")) { command("QUIT", ""); break; }
        else printf(tr("Commands: user, pass, ls, pwd, get <remote> [local], put <local> [remote], quit\n"));
        if (!ok) g_failed = 1;
    }
    close(g_ctrl);
    return g_failed || g_lost;
}
