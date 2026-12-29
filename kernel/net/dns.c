/* =============================================================================
 * ZeruX OS - DNS (Domain Name System) Client
 * File: kernel/net/dns.c
 * =============================================================================
 */

#include "klog.h"
#include "dns.h"
#include "udp.h"
#include "net.h"
#include "random.h"
#include "serial.h"
#include "kheap.h"
#include "task.h"
#include "timer.h"

#define DNS_SERVER_PORT 53
#define DNS_CLIENT_PORT 5353

#pragma pack(push, 1)
typedef struct {
    uint16_t txid;
    uint16_t flags;
    uint16_t questions;
    uint16_t answer_rrs;
    uint16_t authority_rrs;
    uint16_t additional_rrs;
} dns_header_t;
#pragma pack(pop)

static volatile bool g_dns_resolved = false;
static volatile bool g_dns_pending = false;
static uint8_t g_dns_result_ip[4];
static uint8_t g_dns_query_ip[4];      /* Sorgunun gönderildiği sunucu */
static uint16_t g_dns_txid = 0;
static uint16_t dns_next_txid(void) {
    uint16_t id = (uint16_t)random_u32();
    return id ? id : 1;
}

/* DNS isim alanını (etiketler veya sıkıştırma pointer'ı) atlar.
 * Başarıda yeni offset'i, sınır dışına çıkılırsa 0 döner. */
static uint32_t dns_skip_name(const uint8_t *data, uint32_t len, uint32_t offset) {
    while (offset < len) {
        uint8_t l = data[offset];
        if (l == 0) return offset + 1;
        if ((l & 0xC0) == 0xC0) {
            if (offset + 2 > len) return 0;
            return offset + 2;
        }
        if (l & 0xC0) return 0;               /* Geçersiz etiket tipi */
        offset += (uint32_t)l + 1;
    }
    return 0;
}

/* Bir DNS yanıtından ilk A kaydını çıkarır. Yan etkisi yoktur; 'data' tamamen
 * güvenilmez kabul edilir ve [data, data+len) dışına asla erişilmez.
 * Dönüş: 1 = adres bulundu, 0 = geçersiz/eksik yanıt veya A kaydı yok. */
int dns_parse_response(const uint8_t *data, uint32_t len, uint16_t txid, uint8_t out_ip[4]) {
    if (!data || len < sizeof(dns_header_t)) return 0;

    const dns_header_t *dns = (const dns_header_t*)data;
    if (ntohs(dns->txid) != txid) return 0;
    uint16_t flags = ntohs(dns->flags);
    if (!(flags & 0x8000)) return 0;          /* QR biti: yanıt olmalı */
    if ((flags & 0x000F) != 0) return 0;      /* RCODE != NOERROR */

    uint32_t offset = sizeof(dns_header_t);

    /* Soruları atla */
    int qcount = ntohs(dns->questions);
    if (qcount > 16) return 0;
    for (int q = 0; q < qcount; q++) {
        offset = dns_skip_name(data, len, offset);
        if (offset == 0 || offset + 4 > len) return 0;
        offset += 4; /* QTYPE + QCLASS */
    }

    /* Yanıtları ayrıştır */
    int acount = ntohs(dns->answer_rrs);
    if (acount > 64) acount = 64;
    for (int a = 0; a < acount; a++) {
        offset = dns_skip_name(data, len, offset);
        if (offset == 0 || offset + 10 > len) return 0;   /* TYPE(2)+CLASS(2)+TTL(4)+RDLEN(2) */

        uint16_t type     = (uint16_t)((data[offset] << 8) | data[offset + 1]);
        uint16_t rclass   = (uint16_t)((data[offset + 2] << 8) | data[offset + 3]);
        uint16_t data_len = (uint16_t)((data[offset + 8] << 8) | data[offset + 9]);
        offset += 10;

        if (offset + data_len > len) return 0;

        if (type == 1 && rclass == 1 && data_len == 4) { /* A Record, IN */
            for (int k = 0; k < 4; k++) out_ip[k] = data[offset + k];
            return 1;
        }
        offset += data_len;
    }
    return 0;
}

static void dns_receive(const uint8_t *data, uint32_t len, uint8_t src_ip[4], uint16_t src_port) {
    if (!g_dns_pending) return;

    /* Yanıt, sorguyu gönderdiğimiz sunucudan ve 53 numaralı porttan gelmeli */
    if (src_port != DNS_SERVER_PORT) return;
    for (int i = 0; i < 4; i++) if (src_ip[i] != g_dns_query_ip[i]) return;

    uint8_t ip[4];
    if (!dns_parse_response(data, len, g_dns_txid, ip)) return;

    for (int i = 0; i < 4; i++) g_dns_result_ip[i] = ip[i];
    g_dns_pending = false;
    g_dns_resolved = true;
}

void dns_init(void) {
    udp_register_listener(DNS_CLIENT_PORT, dns_receive);
    kdbg("dns", "Client Initialized on UDP Port %u.", DNS_CLIENT_PORT);
}

/* "google.com" -> "\x06google\x03com\x00"
 * buffer'a en fazla cap bayt yazar. Geçersiz isim veya yer yetersizse -1 döner. */
#define DNS_MAX_NAME_LEN   253
#define DNS_MAX_LABEL_LEN  63
int dns_encode_name(uint8_t *buffer, uint32_t cap, const char *domain) {
    uint32_t dlen = 0;
    while (domain[dlen]) {
        if (++dlen > DNS_MAX_NAME_LEN) return -1;
    }
    if (dlen == 0) return -1;
    if (dlen + 2 > cap) return -1;   /* Kodlanmış uzunluk = dlen + 2 */

    uint32_t j = 0, start = 0;
    for (uint32_t i = 0; i <= dlen; i++) {
        if (domain[i] == '.' || domain[i] == '\0') {
            uint32_t label_len = i - start;
            if (label_len == 0) {
                /* Sondaki tek nokta ("example.com.") kabul edilir, boş etiket edilmez */
                if (domain[i] == '\0' && i > 0) break;
                return -1;
            }
            if (label_len > DNS_MAX_LABEL_LEN) return -1;
            buffer[j++] = (uint8_t)label_len;
            for (uint32_t k = 0; k < label_len; k++) buffer[j++] = (uint8_t)domain[start + k];
            start = i + 1;
        }
    }
    buffer[j++] = 0;
    return (int)j;
}

bool dns_resolve(const char *hostname, uint8_t out_ip[4]) {
    if (!hostname || !out_ip) return false;

    uint8_t packet[512];
    kmemset(packet, 0, sizeof(packet));

    g_dns_pending = false;
    g_dns_resolved = false;
    g_dns_txid = dns_next_txid();

    dns_header_t *dns = (dns_header_t*)packet;
    dns->txid = htons(g_dns_txid);
    dns->flags = htons(0x0100); /* Standard Query */
    dns->questions = htons(1);

    /* QTYPE + QCLASS için 4 bayt yer bırak */
    int name_len = dns_encode_name(packet + sizeof(dns_header_t),
                                      sizeof(packet) - sizeof(dns_header_t) - 4, hostname);
    if (name_len < 0) {
        kwarn("dns", "Rejected invalid hostname");
        return false;
    }

    uint32_t offset = sizeof(dns_header_t) + (uint32_t)name_len;
    packet[offset++] = 0x00; /* Type A */
    packet[offset++] = 0x01;
    packet[offset++] = 0x00; /* Class IN */
    packet[offset++] = 0x01;

    uint32_t req_len = offset;

    uint8_t target_ip[4];
    target_ip[0] = (g_dns_ip >> 24) & 0xFF;
    target_ip[1] = (g_dns_ip >> 16) & 0xFF;
    target_ip[2] = (g_dns_ip >> 8) & 0xFF;
    target_ip[3] = g_dns_ip & 0xFF;
    for (int i = 0; i < 4; i++) g_dns_query_ip[i] = target_ip[i];

    kdbg("dns", "Resolving '%s' via %d.%d.%d.%d", hostname, target_ip[0], target_ip[1], target_ip[2], target_ip[3]);

    g_dns_pending = true;
    udp_send(target_ip, DNS_CLIENT_PORT, DNS_SERVER_PORT, packet, req_len);

    int timeout = 50; /* 50 * 100ms = 5s */
    while (!g_dns_resolved && timeout-- > 0) {
        task_sleep_ms(100);
    }
    g_dns_pending = false;

    if (g_dns_resolved) {
        out_ip[0] = g_dns_result_ip[0];
        out_ip[1] = g_dns_result_ip[1];
        out_ip[2] = g_dns_result_ip[2];
        out_ip[3] = g_dns_result_ip[3];
        return true;
    }

    return false;
}
