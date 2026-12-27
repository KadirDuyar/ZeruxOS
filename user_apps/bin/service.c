/* =============================================================================
 * service — çalışan servisleri gösterir ve yönetir
 * =============================================================================
 * Kullanım:  service                 liste
 *            service start AD         stop AD | restart AD
 *            service network restart  adresi yeniden al (kernel komutu)
 *            service reload           cfg/services.cfg dosyasını yeniden okut
 *
 * init'e olay kanalından istek yazar ve yanıtını bekler (biçim: bin/init.c).
 */
#include "apptest.h"
#include "kctl.h"
#include "lang.h"
#include "poll.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include <errno.h>

#define ANSWER_MS 3000

/* Yanıt satırlarını out'a ekler. Dönüş: init'in sonucu 0 | 1; -1: kanal yok, -2: yanıt yok */
static int ask(const char *cmd, const char *name, char *out, int size) {
    static char buf[2048];
    static int serial;
    char line[72], want[40];
    int fd = event_open(0), used = 0, t0 = uptime_ms();
    out[0] = '\0';
    if (fd < 0) return -1;

    int id = getpid() * 100 + serial++ % 100;
    int n = snprintf(line, sizeof(line), "service-request %d %s %s", id, cmd, name ? name : "");
    snprintf(want, sizeof(want), " app service-reply %d ", id);
    if (n >= (int)sizeof(line) || write(fd, line, n) < 0) { int e = errno; close(fd); errno = e; return -1; }

    for (int left; (left = ANSWER_MS - (uptime_ms() - t0)) > 0; ) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, left) <= 0) break;
        if ((n = read(fd, buf, sizeof(buf) - 1)) <= 0) break;
        buf[n] = '\0';
        for (char *l = buf, *nl; l && *l; l = nl ? nl + 1 : 0) {
            if ((nl = strchr(l, '\n'))) *nl = '\0';
            char *a = strstr(l, want);
            if (!a) continue;
            a += strlen(want);
            if (a[0] == '=' && a[1] == ' ') { close(fd); return a[2] != '0'; }
            int k = strlen(a);
            if (used + k + 2 > size) continue;
            memcpy(out + used, a, k);
            used += k;
            out[used++] = '\n';
            out[used] = '\0';
        }
    }
    close(fd);
    return -2;
}

static int self_test(void) {
    static char out[2048];
    app_check(ask("list", 0, out, sizeof(out)) == 0 && strstr(out, "httpd never stopped"), "service: init servisleri listeliyor");
    app_check(ask("start", "httpd", out, sizeof(out)) == 0, "service: baslat");
    app_check(ask("list", 0, out, sizeof(out)) == 0 && strstr(out, "httpd never running"), "service: servis calisiyor");
    app_check(ask("stop", "httpd", out, sizeof(out)) == 0, "service: durdur");
    int stopped = 0;
    for (int i = 0; i < 30 && !stopped; i++) {
        sleep(100);
        stopped = ask("list", 0, out, sizeof(out)) == 0 && strstr(out, "httpd never stopped") != 0;
    }
    app_check(stopped, "service: durdurulan servis yeniden baslamaz");
    app_check(ask("start", "yok-boyle", out, sizeof(out)) == 1 && ask("stop", "desktop", out, sizeof(out)) == 1 &&
              ask("sacma", "httpd", out, sizeof(out)) == 1, "service: gecersiz istek reddedilir");
    app_check(ask("reload", 0, out, sizeof(out)) == 0 && ask("list", 0, out, sizeof(out)) == 0 && strstr(out, "httpd never stopped"), "service: dosya yeniden okunur");
    return g_apptest_fail != 0;
}

static void print_list(char *out) {
    printf("%-14s %-8s %s\n", tr("SERVICE"), tr("POLICY"), tr("STATE"));
    for (char *l = out, *nl; l && *l; l = nl ? nl + 1 : 0) {
        if ((nl = strchr(l, '\n'))) *nl = '\0';
        char *b = strchr(l, ' '), *c = b ? strchr(b + 1, ' ') : 0;
        if (!c) continue;
        *b++ = *c++ = '\0';
        printf("%-14s %-8s %s\n", l, b, c);
    }
}

int main(int argc, char **argv) {
    static char out[2048];
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (argc == 3 && !strcmp(argv[1], "network") && !strcmp(argv[2], "restart")) {
        if (kctl("service network restart", out, sizeof(out)) < 0) { printf("service: %s\n", strerror(errno)); return 1; }
        printf("%s", out);
        return 0;
    }
    static const char *const OLD[][2] = { { "liste", "list" }, { "baslat", "start" }, { "durdur", "stop" }, { "yeniden", "restart" }, { "yenile", "reload" } };
    const char *cmd = argc > 1 ? argv[1] : "list";
    for (int i = 0; i < 5; i++) if (!strcmp(cmd, OLD[i][0])) cmd = OLD[i][1];
    int one = !strcmp(cmd, "start") || !strcmp(cmd, "stop") || !strcmp(cmd, "restart");
    if (argc != (one ? 3 : argc > 1 ? 2 : 1) || (!one && strcmp(cmd, "list") && strcmp(cmd, "reload")) || (one && strchr(argv[2], ' '))) {
        printf(tr("Usage: service [list | start NAME | stop NAME | restart NAME | reload]\n"));
        return 2;
    }
    int r = ask(cmd, one ? argv[2] : 0, out, sizeof(out));
    if (r == -1) { printf("service: %s\n", errno == EACCES ? tr("this needs system permission: sudo service ...") : strerror(errno)); return 1; }
    if (r == -2) { printf(tr("service: init did not respond\n")); return 1; }
    if (!strcmp(cmd, "list")) print_list(out);
    else printf("%s%s%s", one ? argv[2] : "", one ? ": " : "", out);
    return r;
}
