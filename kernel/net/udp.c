/* =============================================================================
 * ZeruX OS - UDP (User Datagram Protocol) Implementation
 * File: kernel/net/udp.c
 * =============================================================================
 */

#include "klog.h"
#include "udp.h"
#include "net.h"
#include "random.h"
#include "serial.h"
#include "kheap.h"
#include "cpu.h"
#include "wait.h"
#include "poll.h"
#include "zerux/abi.h"

#define MAX_UDP_LISTENERS 64

typedef struct {
    uint16_t port;
    udp_listener_t callback;
    bool active;
} udp_listener_entry_t;

static udp_listener_entry_t g_listeners[MAX_UDP_LISTENERS];

/* Kullanıcı alanı soketleri. Paketleri netd iş parçacığı kuyruğa koyar. */
#define UDP_RXQ_MAX     16      /* okunmayan paket sınırı: fazlası düşer (UDP'de olağan) */

typedef struct udp_dgram {
    struct udp_dgram *next;
    uint32_t ip;
    uint16_t port;
    uint16_t len;
    uint8_t  data[];
} udp_dgram_t;

typedef struct {
    bool              used;
    uint16_t          port;          /* 0 = henüz bağlanmadı */
    uint32_t          peer_ip;
    uint16_t          peer_port;     /* 0 = connect() yapılmadı */
    uint32_t          sent_ip;       /* en son buraya yollandı: yanıtı güvenlik duvarından geçer */
    uint16_t          sent_port;
    udp_dgram_t      *head, *tail;
    uint32_t          count;
    wait_queue_head_t rxq;
} udp_sock_t;

static udp_sock_t g_udp_socks[MAX_UDP_SOCKETS];

static bool udp_port_used(uint16_t port) {
    for (int i = 0; i < MAX_UDP_LISTENERS; i++) if (g_listeners[i].active && g_listeners[i].port == port) return true;
    for (int i = 0; i < MAX_UDP_SOCKETS; i++) if (g_udp_socks[i].used && g_udp_socks[i].port == port) return true;
    return false;
}

/* 127.x ile kendi adresimiz aynı makinedir */
static uint32_t udp_canon(uint32_t ip) { return (ip >> 24) == 127 ? g_local_ip : ip; }

bool udp_expects(uint32_t ip, uint16_t port, uint16_t local_port) {
    for (int i = 0; i < MAX_UDP_LISTENERS; i++)      /* kernelin DHCP ve DNS istemcileri; yanıtı kendileri doğrular */
        if (g_listeners[i].active && g_listeners[i].port == local_port) return true;
    for (int i = 0; i < MAX_UDP_SOCKETS; i++) {
        const udp_sock_t *s = &g_udp_socks[i];
        if (s->used && s->port == local_port && s->sent_port == port && udp_canon(s->sent_ip) == ip) return true;
    }
    return false;
}

static udp_sock_t *udp_sock(int id) {
    return (id >= 0 && id < MAX_UDP_SOCKETS && g_udp_socks[id].used) ? &g_udp_socks[id] : NULL;
}

void udp_init(void) {
    for (int i = 0; i < MAX_UDP_LISTENERS; i++) {
        g_listeners[i].active = false;
    }
    kdbg("udp", "User Datagram Protocol Layer Initialized.");
}

bool udp_register_listener(uint16_t port, udp_listener_t callback) {
    if (!callback) return false;
    
    if (udp_port_used(port)) return false;
    
    /* Bos yer bul */
    for (int i = 0; i < MAX_UDP_LISTENERS; i++) {
        if (!g_listeners[i].active) {
            g_listeners[i].port = port;
            g_listeners[i].callback = callback;
            g_listeners[i].active = true;
            kdbg("udp", "Listener registered on port %u", port);
            return true;
        }
    }
    return false;
}

/* UDP Pseudo-Header (for Checksum Calculation) */
#pragma pack(push, 1)
typedef struct {
    uint32_t src_ip;
    uint32_t dest_ip;
    uint8_t zeros;
    uint8_t protocol;
    uint16_t udp_length;
} udp_pseudo_hdr_t;
#pragma pack(pop)

void udp_send(uint8_t target_ip[4], uint16_t src_port, uint16_t dest_port, const uint8_t *payload, uint32_t payload_len) {
    uint32_t udp_total_len = sizeof(udp_hdr_t) + payload_len;
    uint8_t *udp_packet = kmalloc(udp_total_len);
    if (!udp_packet) return;
    
    udp_hdr_t *udp = (udp_hdr_t*)udp_packet;
    udp->src_port = htons(src_port);
    udp->dest_port = htons(dest_port);
    udp->length = htons(udp_total_len);
    udp->checksum = 0; /* Optional in IPv4, but good practice to calculate */
    
    kmemcpy(udp_packet + sizeof(udp_hdr_t), payload, payload_len);
    
    /* Pseudo-header checksum hesaplama (opsiyonel ancak dhcp/dns sunuculari dogrulayabilir) */
    uint32_t src = htonl(net_source_ip(((uint32_t)target_ip[0] << 24) | (target_ip[1] << 16) | (target_ip[2] << 8) | target_ip[3]));
    uint32_t dst = htonl((target_ip[0] << 24) | (target_ip[1] << 16) | (target_ip[2] << 8) | target_ip[3]);
    
    uint32_t sum = 0;
    sum += (src & 0xFFFF);
    sum += (src >> 16);
    sum += (dst & 0xFFFF);
    sum += (dst >> 16);
    sum += htons(17); /* Protocol 17 (UDP) */
    sum += htons(udp_total_len);
    
    uint16_t *udp_ptr = (uint16_t*)udp_packet;
    for (size_t i = 0; i < udp_total_len / 2; i++) {
        sum += udp_ptr[i];
    }
    
    if (udp_total_len & 1) {
        sum += udp_packet[udp_total_len - 1];   /* tek kalan bayt 16 bitin düşük yarısıdır */
    }
    
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    
    udp->checksum = ~(uint16_t)sum;
    if (udp->checksum == 0) udp->checksum = 0xFFFF;
    
    /* IPv4 katmanina pasla */
    net_ipv4_send(target_ip, 17, udp_packet, udp_total_len);
    
    kfree(udp_packet);
}

void udp_receive(const uint8_t *ipv4_packet, const udp_hdr_t *udp, uint32_t total_len) {
    if (total_len < sizeof(udp_hdr_t)) return;
    
    uint16_t dest_port = ntohs(udp->dest_port);
    uint16_t src_port = ntohs(udp->src_port);
    uint16_t udp_len = ntohs(udp->length);
    
    if (udp_len > total_len) udp_len = total_len;
    if (udp_len < sizeof(udp_hdr_t)) return; /* payload_len underflow koruması */

    uint32_t payload_len = udp_len - sizeof(udp_hdr_t);
    const uint8_t *payload = (const uint8_t*)udp + sizeof(udp_hdr_t);
    
    const ipv4_hdr_t *ipv4 = (const ipv4_hdr_t*)ipv4_packet;
    uint8_t src_ip[4];
    uint32_t ip_addr = ntohl(ipv4->src_ip);
    src_ip[0] = (ip_addr >> 24) & 0xFF;
    src_ip[1] = (ip_addr >> 16) & 0xFF;
    src_ip[2] = (ip_addr >> 8) & 0xFF;
    src_ip[3] = ip_addr & 0xFF;
    
    /* Listeners'lara gonder */
    for (int i = 0; i < MAX_UDP_LISTENERS; i++) {
        if (g_listeners[i].active && g_listeners[i].port == dest_port) {
            g_listeners[i].callback(payload, payload_len, src_ip, src_port);
            return; /* Paketi isledik */
        }
    }
    
    /* Kullanıcı alanı soketi; dinleyen yoksa paket sessizce düşer */
    uint32_t fl = irq_save();
    for (int i = 0; i < MAX_UDP_SOCKETS; i++) {
        udp_sock_t *s = &g_udp_socks[i];
        if (!s->used || s->port != dest_port) continue;
        if (s->peer_port && (s->peer_port != src_port || udp_canon(s->peer_ip) != ip_addr)) break;
        udp_dgram_t *d = s->count < UDP_RXQ_MAX ? kmalloc(sizeof(*d) + payload_len) : NULL;
        if (!d) { g_net_rx_dropped++; break; }
        d->next = NULL;
        d->ip   = (ip_addr == g_local_ip) ? 0x7F000001u : ip_addr;   /* accept() ile aynı kural */
        d->port = src_port;
        d->len  = (uint16_t)payload_len;
        kmemcpy(d->data, payload, payload_len);
        if (s->tail) s->tail->next = d; else s->head = d;
        s->tail = d;
        s->count++;
        wake_up_all(&s->rxq);
        break;
    }
    irq_restore(fl);
}

/* =============================================================================
 * Kullanıcı alanı UDP soketleri
 * =============================================================================
 */
int udp_sock_open(void) {
    uint32_t fl = irq_save();
    int id = -ZX_ENFILE;
    for (int i = 0; i < MAX_UDP_SOCKETS && id < 0; i++) {
        if (g_udp_socks[i].used) continue;
        kmemset(&g_udp_socks[i], 0, sizeof(g_udp_socks[i]));
        init_waitqueue_head(&g_udp_socks[i].rxq);
        g_udp_socks[i].used = true;
        id = i;
    }
    irq_restore(fl);
    return id;
}

void udp_sock_close(int id) {
    uint32_t fl = irq_save();
    udp_sock_t *s = udp_sock(id);
    if (s) {
        while (s->head) {
            udp_dgram_t *d = s->head;
            s->head = d->next;
            kfree(d);
        }
        s->tail = NULL;
        s->used = false;
        wake_up_all(&s->rxq);
    }
    irq_restore(fl);
}

int udp_sock_bind(int id, uint16_t port) {
    uint32_t fl = irq_save();
    udp_sock_t *s = udp_sock(id);
    int r = 0;
    if (!s) r = -ZX_EBADF;
    else if (s->port) r = -ZX_EINVAL;                    /* zaten bağlı */
    else if (port) { if (udp_port_used(port)) r = -ZX_EADDRINUSE; }
    else {                                               /* tahmin edilemeyen boş port */
        for (int k = 0; k < 64 && !port; k++) {
            uint16_t p = (uint16_t)(49152u + (random_u32() & 16383u));
            if (!udp_port_used(p)) port = p;
        }
        if (!port) r = -ZX_EADDRINUSE;
    }
    if (r == 0) s->port = port;
    irq_restore(fl);
    return r;
}

int udp_sock_connect(int id, uint32_t ip, uint16_t port) {
    udp_sock_t *s = udp_sock(id);
    if (!s) return -ZX_EBADF;
    if (!ip || !port) return -ZX_EINVAL;
    if (!s->port) {
        int r = udp_sock_bind(id, 0);
        if (r < 0) return r;
    }
    uint32_t fl = irq_save();
    s->peer_ip = ip;
    s->peer_port = port;
    irq_restore(fl);
    return 0;
}

int udp_sock_send(int id, const void *buf, uint32_t len, uint32_t ip, uint16_t port) {
    udp_sock_t *s = udp_sock(id);
    if (!s) return -ZX_EBADF;
    if (len > ZX_UDP_MAX) return -ZX_EMSGSIZE;
    if (!ip && !port) {
        if (!s->peer_port) return -ZX_ENOTCONN;
        ip = s->peer_ip;
        port = s->peer_port;
    }
    if (!ip || !port) return -ZX_EINVAL;
    if (!s->port) {
        int r = udp_sock_bind(id, 0);
        if (r < 0) return r;
    }
    uint8_t to[4] = { (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip };
    s->sent_ip   = ip;
    s->sent_port = port;
    udp_send(to, s->port, port, buf, len);
    return (int)len;
}

int udp_sock_recv(int id, void *buf, uint32_t len, uint32_t *ip, uint16_t *port, bool wait) {
    uint32_t fl = irq_save();
    udp_sock_t *s;
    while ((s = udp_sock(id)) != NULL && !s->head) {
        if (!wait) { irq_restore(fl); return -ZX_EAGAIN; }
        if (wait_event_signal(&s->rxq, WAIT_FOREVER) < 0) { irq_restore(fl); return -ZX_EINTR; }
    }
    if (!s) { irq_restore(fl); return -ZX_EBADF; }
    udp_dgram_t *d = s->head;
    s->head = d->next;
    if (!s->head) s->tail = NULL;
    s->count--;
    irq_restore(fl);

    if (len > d->len) len = d->len;                      /* sığmayan kısım atılır (POSIX) */
    kmemcpy(buf, d->data, len);
    if (ip) *ip = d->ip;
    if (port) *port = d->port;
    kfree(d);
    return (int)len;
}

int udp_sock_waiting(int id) {
    uint32_t fl = irq_save();
    const udp_sock_t *s = udp_sock(id);
    int n = s && s->head ? s->head->len : 0;
    irq_restore(fl);
    return n;
}

uint32_t udp_sock_pulse(int id, short events) {
    const udp_sock_t *s = udp_sock(id);
    return s && (events & POLLIN) ? s->rxq.seq : 0;
}

int udp_sock_poll(int id, short events) {
    udp_sock_t *s = udp_sock(id);
    if (!s) return POLLERR;
    return ((s->head ? POLLIN : 0) | POLLOUT) & events;
}

bool udp_sock_info(int id, uint16_t *port, uint32_t *peer_ip, uint16_t *peer_port) {
    const udp_sock_t *s = udp_sock(id);
    if (!s || !s->port) return false;
    *port = s->port;
    *peer_ip = s->peer_ip;
    *peer_port = s->peer_port;
    return true;
}
