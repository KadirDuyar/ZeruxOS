/* =============================================================================
 * ZeruX — ağ yardımcıları ve DNS çözümleyici (libznet: libc/resolv.c)
 * =============================================================================
 * IPv4 adresleri uint32_t olarak ağ bayt sırasındadır (sin_addr ile aynı).
 */
#ifndef _USER_NET_H
#define _USER_NET_H

#include <stdint.h>
#include "syscall.h"

static inline uint16_t htons(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint16_t ntohs(uint16_t v) { return htons(v); }
static inline uint32_t htonl(uint32_t v) {
    return (v << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
}
static inline uint32_t ntohl(uint32_t v) { return htonl(v); }

#define NET_IP_TEXT 16                                    /* "255.255.255.255" + '\0' */
int   net_parse_ip(const char *text, uint32_t *addr);     /* 0 | -1 */
char *net_format_ip(uint32_t addr, char out[NET_IP_TEXT]);

void  net_addr(struct sockaddr_in *sa, uint32_t addr, int port);
int   net_dial(uint32_t addr, int port);                  /* bağlı TCP soketi | -1 (errno) */
int   net_write_all(int fd, const void *buf, int len);    /* 0 | -1 */

#define DNS_PORT 53
int   dns_server(uint32_t *addr);                         /* sistemin DNS sunucusu: 0 | -1 */

/* Tek bir sunucuya A kaydı sorar. Yanıt gelmezse her biri timeout_ms bekleyen
 * 3 deneme yapar. 0 | -1: ENOENT (ad yok), ETIMEDOUT, EINVAL (geçersiz ad). */
int   dns_query(const char *host, uint32_t server, int port, int timeout_ms, uint32_t *addr);

/* "1.2.3.4", "localhost" veya alan adı -> adres. 0 | -1 (errno) */
int   net_resolve(const char *host, uint32_t *addr);

#endif
