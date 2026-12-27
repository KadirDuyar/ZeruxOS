/* =============================================================================
 * libznet — adres çevirme ve DNS çözümleyici
 * =============================================================================
 * Ağdan gelen her bayt güvenilmez kabul edilir: yanıt yalnızca sorulan sunucudan
 * (connect), doğru işlem numarası ve sorunun aynısıyla gelmişse okunur; bütün
 * uzunluklar sınanır.
 */
#include "net.h"
#include "string.h"
#include <errno.h>
#include <poll.h>

int net_parse_ip(const char *s, uint32_t *addr) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int n = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { n = n * 10 + (*s++ - '0'); digits++; }
        if (!digits || digits > 3 || n > 255 || *s != (i < 3 ? '.' : '\0')) return -1;
        s++;
        v = (v << 8) | (uint32_t)n;
    }
    *addr = htonl(v);
    return 0;
}

char *net_format_ip(uint32_t addr, char out[NET_IP_TEXT]) {
    uint32_t v = ntohl(addr);
    int o = 0;
    for (int i = 3; i >= 0; i--) {
        int b = (int)((v >> (i * 8)) & 0xFF);
        if (b >= 100) out[o++] = (char)('0' + b / 100);
        if (b >= 10) out[o++] = (char)('0' + b / 10 % 10);
        out[o++] = (char)('0' + b % 10);
        out[o++] = i ? '.' : '\0';
    }
    return out;
}

void net_addr(struct sockaddr_in *sa, uint32_t addr, int port) {
    memset(sa, 0, sizeof(*sa));
    sa->sin_family = AF_INET;
    sa->sin_port = htons((uint16_t)port);
    sa->sin_addr = addr;
}

int net_dial(uint32_t addr, int port) {
    struct sockaddr_in sa;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    net_addr(&sa, addr, port);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0) return s;
    int e = errno;
    close(s);
    errno = e;
    return -1;
}

int net_write_all(int fd, const void *buf, int len) {
    const char *p = (const char *)buf;
    while (len > 0) {
        int w = write(fd, p, len);
        if (w <= 0) return -1;
        p += w;
        len -= w;
    }
    return 0;
}

int dns_server(uint32_t *addr) {
    char text[400], ip[NET_IP_TEXT];
    int fd = open("/live/netstats", O_RDONLY), n = 0, r, i = 0;
    if (fd < 0) return -1;
    while (n < (int)sizeof(text) - 1 && (r = read(fd, text + n, (int)sizeof(text) - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    const char *p = strstr(text, "\"dns\":\"");
    if (!p) { errno = ENOENT; return -1; }
    for (p += 7; *p && *p != '"' && i < NET_IP_TEXT - 1; ) ip[i++] = *p++;
    ip[i] = '\0';
    if (net_parse_ip(ip, addr) == 0 && *addr != 0) return 0;
    errno = ENOENT;
    return -1;
}

/* ── DNS iletisi ────────────────────────────────────────────────────────── */
#define DNS_HDR 12
#define DNS_MSG 512
static int be16(const uint8_t *p) { return (p[0] << 8) | p[1]; }

/* "a.bc" -> \1a\2bc\0. Yazılan bayt | -1 */
static int put_name(uint8_t *out, const char *host) {
    int len = strlen(host), o = 0, i = 0;
    if (len > 0 && host[len - 1] == '.') len--;           /* "example.com." geçerli */
    if (len < 1 || len > 253) return -1;
    while (i < len) {
        int start = i;
        while (i < len && host[i] != '.') {
            if ((unsigned char)host[i] <= ' ' || (unsigned char)host[i] >= 127) return -1;
            i++;
        }
        if (i == start || i - start > 63 || i == len - 1) return -1;
        out[o++] = (uint8_t)(i - start);
        while (start < i) out[o++] = (uint8_t)host[start++];
        i++;                                              /* '.' */
    }
    out[o++] = 0;
    return o;
}

/* Adı atlar: sonraki konum | -1 */
static int skip_name(const uint8_t *m, int len, int at) {
    while (at < len) {
        int l = m[at];
        if (l == 0) return at + 1;
        if ((l & 0xC0) == 0xC0) return at + 2 <= len ? at + 2 : -1;
        if (l & 0xC0) return -1;
        at += l + 1;
    }
    return -1;
}

/* 1 = adres bulundu, 0 = bu sorgunun yanıtı değil ya da bozuk, -1 = ad/adres yok */
static int parse_reply(const uint8_t *m, int len, const uint8_t *q, int qlen, uint32_t *addr) {
    if (len < qlen || m[0] != q[0] || m[1] != q[1] || !(m[2] & 0x80) || be16(m + 4) != 1) return 0;
    for (int i = DNS_HDR; i < qlen; i++) if (tolower(m[i]) != tolower(q[i])) return 0;
    int rcode = m[3] & 15;
    if (rcode == 3) return -1;                            /* böyle bir ad yok */
    if (rcode) return 0;                                  /* sunucu hatası: yeniden dene */
    int at = qlen;
    for (int left = be16(m + 6); left > 0; left--) {
        at = skip_name(m, len, at);
        if (at < 0 || at + 10 > len) return 0;
        int type = be16(m + at), cls = be16(m + at + 2), dlen = be16(m + at + 8);
        at += 10;
        if (at + dlen > len) return 0;
        if (type == 1 && cls == 1 && dlen == 4) { memcpy(addr, m + at, 4); return 1; }
        at += dlen;                                       /* CNAME vb.: adres arkadan gelir */
    }
    return -1;
}

static uint32_t tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return lo ^ hi;
}

int dns_query(const char *host, uint32_t server, int port, int timeout_ms, uint32_t *addr) {
    static uint32_t mix = 2166136261u;
    uint8_t q[DNS_MSG], m[DNS_MSG];
    struct sockaddr_in sa;

    memset(q, 0, DNS_HDR);
    q[2] = 1;                                             /* özyinelemeli sorgu */
    q[5] = 1;                                             /* bir soru */
    int n = put_name(q + DNS_HDR, host);
    if (n < 0) { errno = EINVAL; return -1; }
    int qlen = DNS_HDR + n;
    q[qlen++] = 0; q[qlen++] = 1;                         /* A */
    q[qlen++] = 0; q[qlen++] = 1;                         /* IN */

    /* connect(): kernel başka adresten gelen paketleri düşürür, yerel port rastgeledir */
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    net_addr(&sa, server, port);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { int e = errno; close(s); errno = e; return -1; }

    int err = ETIMEDOUT;
    for (int attempt = 0; attempt < 3; attempt++) {
        mix = (mix ^ tsc()) * 16777619u;
        q[0] = (uint8_t)(mix >> 24);
        q[1] = (uint8_t)(mix >> 13);
        if (write(s, q, qlen) != qlen) { err = errno; break; }
        /* En fazla 8 ilgisiz paket atlanır; sahte paket yağmuru denemeyi uzatamaz */
        for (int k = 0; k < 8; k++) {
            struct pollfd pf = { s, POLLIN, 0 };
            if (poll(&pf, 1, timeout_ms) <= 0) break;
            int r = recvfrom(s, m, sizeof(m), MSG_DONTWAIT, 0, 0);
            int got = r > 0 ? parse_reply(m, r, q, qlen, addr) : 0;
            if (got > 0) { close(s); return 0; }
            if (got < 0) { close(s); errno = ENOENT; return -1; }
        }
    }
    close(s);
    errno = err;
    return -1;
}

int net_resolve(const char *host, uint32_t *addr) {
    uint32_t server;
    if (net_parse_ip(host, addr) == 0) return 0;
    if (!strcasecmp(host, "localhost")) { *addr = htonl(0x7F000001u); return 0; }
    if (dns_server(&server) < 0) return -1;
    return dns_query(host, server, DNS_PORT, 2000, addr);
}
