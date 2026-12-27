/* =============================================================================
 * olay — kernel'in olay kanalını gösterir
 * =============================================================================
 * Kullanım:  olay            yeni olayları geldikçe yazar (Ctrl+C ile çıkılır)
 *            olay history    önce son 64 olayı yazar, sonra beklemeyi sürdürür
 *            olay test       kendini sınar
 */
#include "apptest.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include <poll.h>
#include <errno.h>
#include <zerux/abi.h>

static int crash(void) {
    volatile int *p = 0;
    __asm__ volatile ("" : "+r"(p));
    *p = 1;
    return 0;
}

static int self_test(void) {
    static char buf[2048];
    int fd = event_open(0);
    struct pollfd p = { fd, POLLIN, 0 };
    app_check(fd >= 0, "olay: kanal acildi");
    if (fd < 0) return 1;
    app_check(write(fd, "sahte", 5) < 0 && errno == EACCES, "olay: yetkisiz program olay duyuramaz");

    const char *av[] = { "olay", "cok", 0 };
    int st = 0, pid = spawn("/disk/fat0/bin/olay.elf", av), seen = 0, t0 = uptime_ms();
    while (!seen && uptime_ms() - t0 < 3000 && poll(&p, 1, 500) >= 0) {
        if (!(p.revents & POLLIN)) continue;
        int n = read(fd, buf, sizeof(buf) - 1);
        if (n <= 0) break;
        buf[n] = '\0';
        seen = strstr(buf, " proc crash olay.elf ") != 0;
    }
    for (int i = 0; pid > 0 && i < 100 && wait_nohang(pid, &st) == 0; i++) sleep(10);
    app_check(pid > 0 && seen, "olay: coken program duyuruluyor");
    close(fd);
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    static char buf[2048];
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (argc > 1 && !strcmp(argv[1], "cok")) return crash();
    int history = argc > 1 && (!strcmp(argv[1], "history") || !strcmp(argv[1], "gecmis"));
    if (argc > 1 && !history) { printf(tr("Usage: olay [history | test]\n")); return 2; }

    int fd = event_open(history), n;
    if (fd < 0) { printf("olay: %s\n", strerror(errno)); return 1; }
    while ((n = read(fd, buf, sizeof(buf))) > 0) write(1, buf, n);
    return 1;
}
