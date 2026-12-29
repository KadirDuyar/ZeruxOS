/* =============================================================================
 * wget — HTTP ile dosya indirir
 * =============================================================================
 * Kullanım:  wget <url> [dosya]      dosya "-" ise içerik ekrana yazılır
 *
 * Ad verilmezse URL'nin son parçası kullanılır. Kök dizin ("/") salt okunur olduğundan oradayken
 * dosya kullanıcının downloads klasörüne kaydedilir. Yarım kalan dosya silinir.
 */
#include "files.h"
#include "http.h"
#include "lang.h"
#include "net.h"
#include "stdio.h"
#include "string.h"
#include <errno.h>

typedef struct {
    char path[PATH_MAX];
    int  fd;                     /* -1 = henüz açılmadı */
    int  used;                   /* buf'ta bekleyen bayt: USB bellekler küçük parçaları çok yavaş yazar */
    char buf[32768];
} out_t;

/* Diskte kullanılamayan karakterler '_' olur; yolun yalnızca son parçası */
static void clean(char *path) {
    char *p = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    for (; *p; p++) if ((unsigned char)*p <= ' ' || strchr("\"*:<>?|\\", *p)) *p = '_';
}

static int open_out(out_t *o) {
    if (o->fd >= 0) return 0;
    o->fd = creat(o->path);
    return o->fd < 0 ? -1 : 0;
}

static int flush(out_t *o) {
    int n = o->used;
    o->used = 0;
    return n ? net_write_all(o->fd, o->buf, n) : 0;
}

static int save(void *arg, const char *data, int len) {
    out_t *o = (out_t *)arg;
    if (open_out(o) < 0) return -1;
    while (len > 0) {
        int n = (int)sizeof(o->buf) - o->used;
        if (n > len) n = len;
        memcpy(o->buf + o->used, data, n);
        o->used += n;
        data += n;
        len -= n;
        if (o->used == (int)sizeof(o->buf) && flush(o) < 0) return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    static http_info_t info;
    static out_t out;
    if (argc < 2 || argc > 3) {
        dprintf(STDERR, tr("usage: wget <url> [file]     (file \"-\": write to the screen)\n"));
        return 2;
    }
    out.fd = -1;
    int to_screen = argc == 3 && !strcmp(argv[2], "-");
    if (to_screen) out.fd = STDOUT;
    else if (argc == 3) {
        if (strlen(argv[2]) >= PATH_MAX) { dprintf(STDERR, tr("wget: file name too long\n")); return 2; }
        strcpy(out.path, argv[2]);
    } else {
        char host[HTTP_HOST_MAX], path[HTTP_PATH_MAX], cwd[PATH_MAX];
        int port;
        if (http_url_parse(argv[1], host, &port, path) < 0) {
            dprintf(STDERR, "wget: %s: %s\n", argv[1], strerror(errno));
            return 1;
        }
        char *query = strchr(path, '?');
        if (query) *query = '\0';
        const char *name = strrchr(path, '/') + 1;
        if (strlen(name) > 100) name = "";
        char dir[PATH_MAX] = "";
        if (getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "/")) {
            path_home("downloads", dir);
            mkdir(dir);
            strcat(dir, "/");
        }
        snprintf(out.path, sizeof(out.path), "%s%s", dir, *name ? name : "index.html");
        clean(out.path);
    }

    int r = http_get(argv[1], save, &out, &info);
    int e = errno, good = r == 0 && info.status >= 200 && info.status < 300;
    if (good && open_out(&out) < 0) { good = 0; r = -1; e = errno; }      /* boş gövde: boş dosya */
    if (to_screen && flush(&out) < 0 && good) { good = 0; r = -1; e = errno; }
    if (!to_screen && out.fd >= 0) {
        int bad = good && flush(&out) < 0;
        if (bad) e = errno;
        if (close(out.fd) < 0 && good && !bad) { bad = 1; e = errno; }           /* son yazma diske inemedi */
        if (bad) { good = 0; r = -1; }
        if (!good) unlink(out.path);
    }
    if (good) {
        if (to_screen) dprintf(STDERR, "\n");
        dprintf(STDERR, tr("wget: %d bytes -> %s\n"), info.received, to_screen ? tr("screen") : out.path);
        return 0;
    }
    if (r == 0) dprintf(STDERR, tr("wget: %s: the server answered with status %d\n"), info.url, info.status);
    else dprintf(STDERR, "wget: %s: %s\n", info.url[0] ? info.url : argv[1], strerror(e));
    return 1;
}
