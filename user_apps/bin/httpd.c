/* =============================================================================
 * httpd — ZeruX statik dosya sunucusu (kullanıcı alanı servisi)
 * =============================================================================
 * /disk/fat0 kök dizinindeki web dosyalarını (html, css, js, png, jpg) sunar;
 * başka hiçbir şey yapmaz: yönetim arayüzü, web terminali ve web masaüstü yoktur.
 * Uzaktan yönetim yalnızca telnetd üzerindendir. Varsayılan olarak kapalıdır
 * (services.cfg: "httpd never ...").
 *
 * Kullanım:  httpd [port] [--max N]      (--max: N bağlantıdan sonra çık; testler için)
 * =============================================================================
 */
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include "http.h"
#include "net.h"
#include <sys/stat.h>

#define CHUNK         4096
#define REQ_TIMEOUT   10000    /* ms: bağlanıp susan istemci sunucuyu meşgul edemez */

static void send_error(int fd, const char *status) {
    http_send_head(fd, status, "text/plain", (unsigned int)strlen(status));
    net_write_all(fd, status, strlen(status));
}

/* Kök dizindeki web dosyaları; alt dizin ve başka uzantı yok. MIME türü | NULL */
static const char *public_type(const char *url) {
    static const struct { const char *ext, *type; } t[] = {
        { ".htm", "text/html" }, { ".html", "text/html" }, { ".css", "text/css" },
        { ".js", "application/javascript" }, { ".png", "image/png" }, { ".jpg", "image/jpeg" },
    };
    const char *dot = strrchr(url, '.');
    if (url[0] != '/' || strchr(url + 1, '/') || strstr(url, "..") || !dot) return 0;
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) if (!strcasecmp(dot, t[i].ext)) return t[i].type;
    return 0;
}

static void handle(int fd) {
    char method[8], url[256], path[300];
    http_reader_t rd;
    http_reader_init(&rd, fd, REQ_TIMEOUT);
    if (http_read_request(&rd, method, sizeof(method), url, sizeof(url)) < 0) return;
    if (strcmp(method, "GET")) { send_error(fd, "501 Not Implemented"); return; }
    if (!strcmp(url, "/")) strcpy(url, "/index.html");

    const char *type = public_type(url);
    if (!type) { send_error(fd, "403 Forbidden"); return; }
    snprintf(path, sizeof(path), "/disk/fat0%s", url);

    struct stat st;
    int f = open(path, O_RDONLY);
    if (f < 0 || fstat(f, &st) < 0 || S_ISDIR(st.st_mode)) {
        if (f >= 0) close(f);
        send_error(fd, "404 Not Found");
        return;
    }
    http_send_head(fd, "200 OK", type, st.st_size);
    static char chunk[CHUNK];
    int r;
    while ((r = read(f, chunk, sizeof(chunk))) > 0 && net_write_all(fd, chunk, r) == 0) { }
    close(f);
}

int main(int argc, char **argv) {
    int port = 80, max_conns = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--max") && i + 1 < argc) max_conns = atoi(argv[++i]);
        else if (atoi(argv[i]) > 0 && atoi(argv[i]) < 65536) port = atoi(argv[i]);
        else { printf("kullanim: httpd [port] [--max N]\n"); return 2; }
    }
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { printf("[httpd] socket: %s\n", strerror(errno)); return 1; }

    struct sockaddr_in sin;
    net_addr(&sin, 0, port);
    if (bind(srv, (struct sockaddr *)&sin, sizeof(sin)) < 0) { printf("[httpd] bind :%d: %s\n", port, strerror(errno)); return 1; }
    if (listen(srv, 5) < 0) { printf("[httpd] listen: %s\n", strerror(errno)); return 1; }
    printf("[httpd] listening on port %d (pid %d)\n", port, getpid());

    for (int served = 0; max_conns <= 0 || served < max_conns; ) {
        int c = accept(srv, 0, 0);
        if (c < 0) { sleep(100); continue; }
        served++;
        handle(c);
        close(c);
    }
    close(srv);
    return 0;
}
