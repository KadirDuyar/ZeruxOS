/* =============================================================================
 * ZeruX OS - UDP (User Datagram Protocol) Header & API
 * File: kernel/include/udp.h
 * =============================================================================
 */

#ifndef UDP_H
#define UDP_H

#include <stdint.h>
#include <stdbool.h>

#pragma pack(push, 1)
typedef struct {
    uint16_t src_port;
    uint16_t dest_port;
    uint16_t length;     /* Header + Data */
    uint16_t checksum;
} udp_hdr_t;
#pragma pack(pop)

/* UDP Dinleyici (Listener) Callback Tipi */
typedef void (*udp_listener_t)(const uint8_t *data, uint32_t len, uint8_t src_ip[4], uint16_t src_port);

/* API Fonksiyonlari */
void udp_init(void);

/* Belirli bir portu dinlemeye alir (Bind) */
bool udp_register_listener(uint16_t port, udp_listener_t callback);

/* UDP paketi gonderir */
void udp_send(uint8_t target_ip[4], uint16_t src_port, uint16_t dest_port, const uint8_t *payload, uint32_t payload_len);

/* Alt katman (IPv4) tarafindan cagirilan alici fonksiyon */
void udp_receive(const uint8_t *ipv4_packet, const udp_hdr_t *udp, uint32_t total_len);

/* Bu adresten bir yanıt bekleniyor mu (güvenlik duvarı sorar) */
bool udp_expects(uint32_t ip, uint16_t port, uint16_t local_port);

/* ── Kullanıcı alanı UDP soketleri (socket.c kullanır) ─────────────────────
 * Adresler ve portlar makine bayt sırasındadır. Hata: -errno (zerux/abi.h). */
#define MAX_UDP_SOCKETS 64
int  udp_sock_open(void);
bool udp_sock_info(int id, uint16_t *port, uint32_t *peer_ip, uint16_t *peer_port);      /* bağlanmamış ya da boş yer: false */
void udp_sock_close(int id);
int  udp_sock_bind(int id, uint16_t port);                       /* 0: boş bir port seç */
int  udp_sock_connect(int id, uint32_t ip, uint16_t port);       /* yalnızca bu adresle konuş */
int  udp_sock_send(int id, const void *buf, uint32_t len, uint32_t ip, uint16_t port);
int  udp_sock_recv(int id, void *buf, uint32_t len, uint32_t *ip, uint16_t *port, bool wait);
int  udp_sock_waiting(int id);                                  /* sıradaki paketin boyu, yoksa 0 */
int  udp_sock_poll(int id, short events);
uint32_t udp_sock_pulse(int id, short events);

#endif /* UDP_H */
