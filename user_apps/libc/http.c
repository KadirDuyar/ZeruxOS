/* =============================================================================
 * libznet — HTTP/1.1 istemcisi ve sunucu yardımcıları
 * =============================================================================
 */
#include "http.h"
#include "net.h"
#include "stdio.h"
#include "string.h"
#include <errno.h>
#include <poll.h>

#define HTTP_TIMEOUT 10000       /* ms: bu kadar süre hiç veri gelmezse vazgeç */
#define HTTP_REDIRECTS 5

/* ── Okuyucu ────────────────────────────────────────────────────────────── */
void http_reader_init(http_reader_t *r, int fd, int timeout_ms) {
    r->fd = fd;
    r->timeout_ms = timeout_ms;
    r->pos = r->len = 0;
}

/* Tampon boşsa doldurur. >0 = okunacak bayt, 0 = bağlantı kapandı, -1 = hata */
static int fill(http_reader_t *r) {
    if (r->pos < r->len) return r->len - r->pos;
    struct pollfd pf = { r->fd, POLLIN, 0 };
    int ready = poll(&pf, 1, r->timeout_ms);
    if (ready == 0) errno = ETIMEDOUT;
    if (ready <= 0) return -1;
    int n = read(r->fd, r->buf, sizeof(r->buf));
    r->pos = 0;
    r->len = n > 0 ? n : 0;
    return n;
}

int http_read_line(http_reader_t *r, char *line, int cap) {
    int n = 0;
    for (;;) {
        int got = fill(r);
        if (got < 0) return -1;
        if (got == 0) { errno = EPROTO; return -1; }
        char c = r->buf[r->pos++];
        if (c == '\n') break;
        if (n >= cap - 1) { errno = EPROTO; return -1; }
        line[n++] = c;
    }
    if (n > 0 && line[n - 1] == '\r') n--;
    line[n] = '\0';
    return n;
}

/* Satır "ad:" ile başlıyorsa değeri, değilse NULL */
static const char *header_value(const char *line, const char *name) {
    while (*name) if (tolower((unsigned char)*line++) != tolower((unsigned char)*name++)) return 0;
    if (*line++ != ':') return 0;
    while (*line == ' ' || *line == '\t') line++;
    return line;
}

/* ── İstemci ────────────────────────────────────────────────────────────── */
int http_url_parse(const char *url, char host[HTTP_HOST_MAX], int *port, char path[HTTP_PATH_MAX]) {
    int n = 0, p = 0;
    if (!strncmp(url, "https://", 8)) { errno = EPROTONOSUPPORT; return -1; }
    if (!strncmp(url, "http://", 7)) url += 7;
    errno = EINVAL;
    /* Boşluk ve denetim karakterleri isteğe başlık sokmak için kullanılabilir */
    for (const char *c = url; *c; c++) if ((unsigned char)*c <= ' ' || (unsigned char)*c >= 127) return -1;

    while (*url && *url != ':' && *url != '/' && *url != '?' && *url != '#') {
        if (*url == '@' || n >= HTTP_HOST_MAX - 1) return -1;
        host[n++] = *url++;
    }
    host[n] = '\0';
    if (n == 0) return -1;
    *port = 80;
    if (*url == ':') {
        int v = 0, digits = 0;
        for (url++; *url >= '0' && *url <= '9' && digits < 6; digits++) v = v * 10 + (*url++ - '0');
        if (!digits || v < 1 || v > 65535) return -1;
        *port = v;
    }
    if (*url && *url != '/' && *url != '?' && *url != '#') return -1;
    if (*url != '/') path[p++] = '/';
    while (*url && *url != '#') {
        if (p >= HTTP_PATH_MAX - 1) return -1;
        path[p++] = *url++;
    }
    path[p] = '\0';
    errno = 0;
    return 0;
}

/* n bayt (n < 0: bağlantı kapanana kadar) gövdeyi sink'e aktarır */
static int copy_body(http_reader_t *r, int n, http_sink_t sink, void *arg, http_info_t *info) {
    while (n != 0) {
        int got = fill(r);
        if (got < 0) return -1;
        if (got == 0) {
            if (n < 0) return 0;
            errno = EPROTO;                               /* söz verilenden kısa */
            return -1;
        }
        if (n > 0 && got > n) got = n;
        if (sink(arg, r->buf + r->pos, got) < 0) return -1;
        r->pos += got;
        info->received += got;
        if (n > 0) n -= got;
    }
    return 0;
}

static int copy_chunked(http_reader_t *r, http_sink_t sink, void *arg, http_info_t *info) {
    char line[HTTP_LINE_MAX];
    for (;;) {
        int size = 0, i = 0;
        if (http_read_line(r, line, sizeof(line)) < 0) return -1;
        for (; i < 7; i++) {
            int c = tolower((unsigned char)line[i]);
            if (c >= '0' && c <= '9') size = size * 16 + (c - '0');
            else if (c >= 'a' && c <= 'f') size = size * 16 + (c - 'a' + 10);
            else break;
        }
        if (i == 0 || (line[i] && line[i] != ';' && line[i] != ' ')) { errno = EPROTO; return -1; }
        if (size == 0) return 0;                          /* bağlantı kapanıyor: ek başlıklar okunmaz */
        if (copy_body(r, size, sink, arg, info) < 0) return -1;
        if (http_read_line(r, line, sizeof(line)) != 0) { errno = EPROTO; return -1; }
    }
}

/* Durum satırı ve başlıklar. 0 | -1 */
static int read_head(http_reader_t *r, int *status, int *length, int *chunked, char *location, int lsz) {
    char line[HTTP_LINE_MAX];
    do {                                                  /* 1xx ara yanıtlarını atla */
        *status = 0;
        *length = -1;
        *chunked = 0;
        location[0] = '\0';
        if (http_read_line(r, line, sizeof(line)) < 0) return -1;
        const char *sp = strchr(line, ' ');
        if (strncmp(line, "HTTP/1.", 7) || !sp) { errno = EPROTO; return -1; }
        *status = atoi(sp + 1);
        if (*status < 100 || *status > 599) { errno = EPROTO; return -1; }
        for (int i = 0; ; i++) {
            const char *v;
            int n = http_read_line(r, line, sizeof(line));
            if (n < 0) return -1;
            if (n == 0) break;
            if (i >= HTTP_LINES_MAX) { errno = EPROTO; return -1; }
            if ((v = header_value(line, "Content-Length"))) {
                int digits = 0, val = 0;
                while (v[digits] >= '0' && v[digits] <= '9' && digits < 10) val = val * 10 + (v[digits++] - '0');
                if (!digits || digits > 9) { errno = EPROTO; return -1; }
                *length = val;
            } else if ((v = header_value(line, "Transfer-Encoding"))) {
                *chunked = !strcasecmp(v, "chunked");
            } else if ((v = header_value(line, "Location"))) {
                if (strlen(v) >= lsz) { errno = EPROTO; return -1; }
                strcpy(location, v);
            }
        }
    } while (*status < 200);
    return 0;
}

int http_get(const char *url, http_sink_t sink, void *arg, http_info_t *info) {
    char host[HTTP_HOST_MAX], path[HTTP_PATH_MAX], next[HTTP_URL_MAX], loc[HTTP_URL_MAX], port_text[8];
    char req[HTTP_URL_MAX + 128];
    http_reader_t rd;
    uint32_t addr;
    int port;

    memset(info, 0, sizeof(*info));
    if (strlen(url) >= HTTP_URL_MAX) { errno = EINVAL; return -1; }
    strcpy(next, url);

    for (;;) {
        strcpy(info->url, next);
        if (http_url_parse(next, host, &port, path) < 0 || net_resolve(host, &addr) < 0) return -1;
        int s = net_dial(addr, port);
        if (s < 0) return -1;

        port_text[0] = '\0';
        if (port != 80) snprintf(port_text, sizeof(port_text), ":%d", port);
        int n = snprintf(req, sizeof(req),
                         "GET %s HTTP/1.1\r\nHost: %s%s\r\nUser-Agent: ZeruX\r\nConnection: close\r\n\r\n",
                         path, host, port_text);
        int length, chunked, r = net_write_all(s, req, n);
        http_reader_init(&rd, s, HTTP_TIMEOUT);
        if (r == 0) r = read_head(&rd, &info->status, &length, &chunked, loc, sizeof(loc));

        int st = info->status;
        int moved = r == 0 && loc[0] && (st == 301 || st == 302 || st == 303 || st == 307 || st == 308);
        if (r == 0 && st < 300 && st != 204)
            r = chunked ? copy_chunked(&rd, sink, arg, info) : copy_body(&rd, length, sink, arg, info);
        int e = errno;
        close(s);
        errno = e;
        if (r < 0 || !moved) return r;

        if (++info->redirects > HTTP_REDIRECTS) { errno = EPROTO; return -1; }
        if (loc[0] == '/' && loc[1] != '/') {             /* aynı sunucuda başka yol */
            if (strlen(loc) >= HTTP_PATH_MAX) { errno = EPROTO; return -1; }
            snprintf(next, sizeof(next), "http://%s%s%s", host, port_text, loc);
        } else if (strstr(loc, "://")) {
            if (strncmp(loc, "http://", 7)) { errno = EPROTONOSUPPORT; return -1; }
            strcpy(next, loc);
        } else { errno = EPROTO; return -1; }
    }
}

/* ── Sunucu ─────────────────────────────────────────────────────────────── */
int http_read_request(http_reader_t *r, char *method, int msz, char *path, int psz) {
    char line[HTTP_LINE_MAX];
    const char *p = line;
    int j = 0;
    if (http_read_line(r, line, sizeof(line)) < 0) return -1;
    while (*p && *p != ' ' && j < msz - 1) method[j++] = *p++;
    method[j] = '\0';
    while (*p && *p != ' ') p++;                          /* uzun yöntem adı yola taşmasın */
    while (*p == ' ') p++;
    for (j = 0; *p && *p != ' ' && *p != '?'; ) {
        if (j >= psz - 1) { errno = EPROTO; return -1; }
        path[j++] = *p++;
    }
    path[j] = '\0';
    for (int i = 0; i < HTTP_LINES_MAX; i++) {
        int n = http_read_line(r, line, sizeof(line));
        if (n <= 0) return n;                             /* 0 = boş satır: başlıklar bitti */
    }
    errno = EPROTO;
    return -1;
}

int http_send_head(int fd, const char *status, const char *type, unsigned int length) {
    char head[256];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                     status, type, length);
    return net_write_all(fd, head, n);
}
