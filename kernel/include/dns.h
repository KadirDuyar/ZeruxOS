/* =============================================================================
 * ZeruX OS - DNS (Domain Name System) Client
 * File: kernel/include/dns.h
 * =============================================================================
 */

#ifndef DNS_H
#define DNS_H

#include <stdint.h>
#include <stdbool.h>

void dns_init(void);

/* Alan adini IP adresine cozer. Ornek: "google.com" -> {142, 250, 190, 46} */
bool dns_resolve(const char *hostname, uint8_t out_ip[4]);

/* Ayrıştırma yardımcıları (yan etkisiz; kernel testleri de kullanır) */
int dns_parse_response(const uint8_t *data, uint32_t len, uint16_t txid, uint8_t out_ip[4]);
int dns_encode_name(uint8_t *buffer, uint32_t cap, const char *domain);   /* uzunluk | -1 */

#endif /* DNS_H */
