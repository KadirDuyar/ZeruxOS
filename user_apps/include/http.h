/* =============================================================================
 * ZeruX — küçük HTTP/1.1 kütüphanesi (libznet: libc/http.c)
 * =============================================================================
 * İstemci (wget) ve sunucu (httpd) aynı okuyucuyu kullanır. HTTPS yoktur.
 */
#ifndef _USER_HTTP_H
#define _USER_HTTP_H

#define HTTP_LINE_MAX  1024      /* tek başlık satırı */
#define HTTP_LINES_MAX 100       /* bir iletideki başlık sayısı */
#define HTTP_HOST_MAX  128
#define HTTP_PATH_MAX  512
#define HTTP_URL_MAX   (HTTP_HOST_MAX + HTTP_PATH_MAX + 16)

/* ── Ortak: tamponlu, süreli okuyucu ───────────────────────────────────── */
typedef struct {
    int  fd, timeout_ms;
    int  pos, len;
    char buf[2048];
} http_reader_t;

void http_reader_init(http_reader_t *r, int fd, int timeout_ms);
int  http_read_line(http_reader_t *r, char *line, int cap);   /* uzunluk | -1; CRLF atılır */

/* ── İstemci ───────────────────────────────────────────────────────────── */
typedef struct {
    int  status;                 /* son yanıtın durum kodu */
    int  redirects;
    int  received;               /* sink'e verilen gövde baytı */
    char url[HTTP_URL_MAX];      /* yönlendirmelerden sonraki adres */
} http_info_t;

/* Gövdenin sıradaki parçası. <0 dönerse indirme durur. */
typedef int (*http_sink_t)(void *arg, const char *data, int len);

/* "[http://]sunucu[:port][/yol]" -> parçalar. 0 | -1 (EINVAL, EPROTONOSUPPORT: https) */
int http_url_parse(const char *url, char host[HTTP_HOST_MAX], int *port, char path[HTTP_PATH_MAX]);

/* GET; en fazla 5 yönlendirme izler. Gövde yalnızca 2xx yanıtında sink'e verilir.
 * 0 = yanıt eksiksiz alındı (durum: info->status) | -1 (errno; EPROTO: bozuk/yarım yanıt) */
int http_get(const char *url, http_sink_t sink, void *arg, http_info_t *info);

/* ── Sunucu ────────────────────────────────────────────────────────────── */
int http_read_request(http_reader_t *r, char *method, int msz, char *path, int psz);   /* 0 | -1 */
int http_send_head(int fd, const char *status, const char *type, unsigned int length); /* 0 | -1 */

#endif
