/* =============================================================================
 * ZeruX OS — Aurora: adresler ve indirme
 * File: user_apps/apps/aurora/fetch.c
 * =============================================================================
 */
#include "fetch.h"
#include "errno.h"
#include "net.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include <poll.h>

#define SELF "/disk/fat0/bin/aurora.elf"
#define DISK "/disk/fat0"

/* ── Adresler ───────────────────────────────────────────────────────────── */

static int prefix(const char *s, const char *p) {
    while (*p) if (tolower((unsigned char)*s++) != *p++) return 0;
    return 1;
}

int url_is_local(const char *url) { return url[0] == '/'; }

int url_from_input(const char *text, char out[URL_MAX]) {
    while (*text == ' ') text++;
    int n = strlen(text);
    while (n > 0 && text[n - 1] == ' ') n--;
    const char *head = "http://";
    if (prefix(text, "file://")) { text += 7; n -= 7; head = ""; }
    else if (text[0] == '/' || prefix(text, "http://") || prefix(text, "https://") || prefix(text, "about:")) head = "";
    if (n <= 0 || n + (int)strlen(head) >= URL_MAX) return -1;
    strcpy(out, head);
    int h = strlen(out);
    memcpy(out + h, text, (size_t)n);
    out[h + n] = '\0';
    return 0;
}

/* "/a/./b/../c?x" -> "/a/c?x"; p[0] == '/' */
static void squash_dots(char *p) {
    char *r = p, *w = p;
    while (*r && *r != '?') {
        char *e = r + 1;
        while (*e && *e != '/' && *e != '?') e++;
        int n = (int)(e - r) - 1, last = *e != '/';
        if (n == 1 && r[1] == '.') { if (last) *w++ = '/'; }
        else if (n == 2 && r[1] == '.' && r[2] == '.') {
            while (w > p && *--w != '/') { }
            if (last) *w++ = '/';
        } else { memmove(w, r, (size_t)(e - r)); w += e - r; }
        r = e;
    }
    memmove(w, r, (size_t)strlen(r) + 1);
}

int url_resolve(const char *base, const char *href, char out[URL_MAX]) {
    static const char HEX[] = "0123456789ABCDEF";
    char ref[URL_MAX], path[2 * URL_MAX];
    if (!strncmp(base, "about:", 6)) base = DISK "/";
    int local = url_is_local(base), n = 0, len = strlen(href);
    while (len > 0 && (unsigned char)href[len - 1] <= ' ') len--;
    int i = 0;
    while (i < len && (unsigned char)href[i] <= ' ') i++;
    for (; i < len && href[i] != '#'; i++) {
        unsigned char ch = (unsigned char)href[i];
        if (ch < ' ' || ch == 127) continue;
        if (n + 4 >= URL_MAX) return -1;
        if (!local && (ch == ' ' || ch > 127)) {
            ref[n++] = '%';
            ref[n++] = HEX[ch >> 4];
            ref[n++] = HEX[ch & 15];
        } else ref[n++] = (char)ch;
    }
    ref[n] = '\0';
    if (!n) return -1;                                     /* boş ya da yalnızca #bölüm */

    int s = 0;
    while (ref[s] && ref[s] != ':' && ref[s] != '/' && ref[s] != '?') s++;
    if (ref[s] == ':') {
        if (prefix(ref, "http://") || prefix(ref, "https://")) { strcpy(out, ref); return 0; }
        if (local && prefix(ref, "file:///")) { strcpy(out, ref + 7); return 0; }
        return -1;                                         /* mailto:, javascript:, file: ... */
    }
    if (ref[0] == '/' && ref[1] == '/') {
        if (n + 5 >= URL_MAX) return -1;
        strcpy(out, "http:");
        strcat(out, ref);
        return 0;
    }

    int root = 0;                                          /* sunucu (ya da disk) bölümünün uzunluğu */
    if (!local) {
        const char *h = strstr(base, "://");
        root = h ? (int)(h - base) + 3 : 0;
        while (base[root] && base[root] != '/' && base[root] != '?') root++;
    } else if (!strncmp(base, DISK "/", 11)) root = 10;

    if (ref[0] == '/') {
        if (local && !strncmp(ref, "/disk/", 6)) root = 0;
        strcpy(path, ref);
    } else {
        int e = root, cut = root;
        for (; base[e] && base[e] != '?'; e++) if (base[e] == '/') cut = e + 1;
        if (ref[0] == '?') cut = e;
        memcpy(path, base + root, (size_t)(cut - root));
        path[cut - root] = '\0';
        if (cut == root) strcpy(path, "/");                /* "http://sunucu" */
        strcat(path, ref);
    }
    squash_dots(path);
    if (root + (int)strlen(path) >= URL_MAX) return -1;
    memmove(out, base, (size_t)root);
    strcpy(out + root, path);
    return 0;
}

/* ── Alt işlem ──────────────────────────────────────────────────────────── */

static http_info_t g_info;
static int g_head_sent;

static int send_line(void) {
    char line[URL_MAX + 16];
    g_head_sent = 1;
    return net_write_all(STDOUT, line, snprintf(line, sizeof(line), "%d %s\n", g_info.status, g_info.url));
}

static int sink(void *arg, const char *data, int len) {
    (void)arg;
    if (!g_head_sent && send_line() < 0) return -1;
    return net_write_all(STDOUT, data, len);
}

int fetch_is_helper(int argc, char **argv) { return argc == 4 && !strcmp(argv[1], "--fetch"); }

/* aurora --fetch <çıktı fd> <url>: "<durum> <adres>\n" + gövde; çıkış kodu = errno */
int fetch_helper(char **argv) {
    dup2(atoi(argv[2]), STDOUT);
    for (int fd = 3; fd < ZX_OPEN_MAX; fd++) close(fd);
    errno = 0;
    int r = http_get(argv[3], sink, 0, &g_info);
    int e = errno;
    if (r == 0 && !g_head_sent) r = send_line();
    return r == 0 ? 0 : e > 0 && e < 256 ? e : EIO;
}

/* ── Pencere tarafı ─────────────────────────────────────────────────────── */

static int   g_pid = -1, g_fd = -1, g_exited, g_code;
static char *g_buf;
static int   g_len, g_cap, g_body, g_status, g_too_big;
static char  g_url[URL_MAX];

int         fetch_error(void)    { return g_too_big ? ERANGE : g_code < 0 || g_code > 255 ? EIO : g_code; }
int         fetch_status(void)   { return g_status; }
const char *fetch_url(void)      { return g_url; }
int         fetch_received(void) { return g_len; }
const char *fetch_body(int *len) { *len = g_len - g_body; return g_buf ? g_buf + g_body : ""; }

static void release(void) {
    if (g_fd >= 0) close(g_fd);
    g_fd = g_pid = -1;
}

void fetch_cancel(void) {
    if (g_pid <= 0) return;
    if (!g_exited) kill_pid(g_pid);
    for (int i = 0; i < 100 && !g_exited; i++) {
        if (wait_nohang(g_pid, &g_code) != 0) g_exited = 1;
        else sleep(10);
    }
    release();
}

int fetch_start(const char *url) {
    int p[2];
    char fd[12];
    fetch_cancel();
    free(g_buf);
    g_buf = 0;
    g_len = g_cap = g_body = g_status = g_too_big = g_exited = g_code = 0;
    strncpy(g_url, url, URL_MAX);
    if (pipe(p) < 0) return -1;
    snprintf(fd, sizeof(fd), "%d", p[1]);
    const char *av[] = { "aurora", "--fetch", fd, url, 0 };
    int pid = spawn(SELF, av), e = errno;
    close(p[1]);
    if (pid < 0) { close(p[0]); errno = e; return -1; }
    g_pid = pid;
    g_fd = p[0];
    return 0;
}

/* 0 | -1: sınır ya da bellek */
static int room_for(int n) {
    if (g_len + n > FETCH_MAX + URL_MAX) return -1;
    if (g_len + n <= g_cap) return 0;
    int cap = g_cap ? g_cap * 2 : 32768;
    char *b = realloc(g_buf, (size_t)cap);
    if (!b) return -1;
    g_buf = b;
    g_cap = cap;
    return 0;
}

/* İlk satırı ayırır */
static void read_head(void) {
    int i = 0, u = 0;
    while (i < g_len && g_buf[i] != '\n') i++;
    if (i == g_len) { g_body = g_len; return; }            /* yanıt hiç gelmedi */
    g_buf[i] = '\0';
    g_status = atoi(g_buf);
    while (u < i && g_buf[u] != ' ') u++;
    if (u < i) strncpy(g_url, g_buf + u + 1, URL_MAX);
    g_body = i + 1;
}

int fetch_pump(void) {
    static char tmp[4096];
    if (g_pid <= 0) return 1;
    for (int i = 0; i < 32 && g_fd >= 0; i++) {            /* sınır: pencere olayları beklemesin */
        struct pollfd p = { g_fd, POLLIN, 0 };
        if (poll(&p, 1, 0) <= 0) break;
        int r = (p.revents & POLLIN) ? read(g_fd, tmp, sizeof(tmp)) : 0;
        if (r > 0 && room_for(r) == 0) { memcpy(g_buf + g_len, tmp, (size_t)r); g_len += r; continue; }
        if (r > 0) { g_too_big = 1; fetch_cancel(); read_head(); return 1; }
        close(g_fd);
        g_fd = -1;
    }
    if (!g_exited && wait_nohang(g_pid, &g_code) != 0) g_exited = 1;
    if (!g_exited || g_fd >= 0) return 0;
    release();
    read_head();
    return 1;
}
