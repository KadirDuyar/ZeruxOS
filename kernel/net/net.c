/* =============================================================================
 * ZeruX OS — Network Stack Implementation (Ethernet, ARP, IPv4, ICMP)
 * File: kernel/net/net.c
 * =============================================================================
 */

#include "klog.h"
#include "net.h"
#include "cpu.h"
#include "rtl8139.h"
#include "rtl8168.h"
#include "serial.h"
#include "kheap.h"
#include "timer.h"
#include "task.h"
#include "keyboard.h"
#include "udp.h"
#include "vfs.h"
#include "fat32.h"
#include "dhcp.h"
#include "firewall.h"
#include "tcp.h"
#include <stddef.h>

/* Global Network Configuration */
static bool g_use_dhcp = true;
uint32_t g_local_ip    = 0x0A00020F; /* 10.0.2.15 Default */
uint32_t g_subnet_mask = 0xFFFFFF00; /* 255.255.255.0 */
uint32_t g_gateway_ip  = 0x0A000202; /* 10.0.2.2 Default */
uint32_t g_dns_ip      = 0x0A000203; /* 10.0.2.3 Default */

/* Global Network Statistics */
uint32_t g_net_rx_packets = 0;
uint32_t g_net_rx_bytes = 0;
uint32_t g_net_tx_packets = 0;
uint32_t g_net_tx_bytes = 0;
uint32_t g_net_rx_dropped = 0;

/* Packet Sniffer Buffer */
pcap_packet_t g_pcap_buffer[PCAP_MAX_PACKETS];
uint32_t g_pcap_head = 0;
uint32_t g_pcap_tail = 0;
uint32_t g_pcap_count = 0;

extern uint32_t timer_get_uptime_ms(void);

void pcap_capture(const uint8_t *packet, uint32_t len) {
    if (len > PCAP_MAX_LEN) len = PCAP_MAX_LEN;
    
    pcap_packet_t *p = &g_pcap_buffer[g_pcap_tail];
    uint32_t ms = timer_get_uptime_ms();
    p->timestamp_sec = ms / 1000;
    p->timestamp_msec = ms % 1000;
    p->len = len;
    kmemcpy(p->data, packet, len);
    
    g_pcap_tail = (g_pcap_tail + 1) % PCAP_MAX_PACKETS;
    if (g_pcap_count < PCAP_MAX_PACKETS) {
        g_pcap_count++;
    } else {
        g_pcap_head = (g_pcap_head + 1) % PCAP_MAX_PACKETS;
    }
}


static uint8_t g_my_mac[6];
static bool g_use_8168 = false;

static inline void hw_get_mac(uint8_t *out) {
    if (g_use_8168) rtl8168_get_mac(out);
    else            rtl8139_get_mac(out);
}

static inline bool hw_send(const void *data, uint32_t len) {
    return g_use_8168 ? rtl8168_send_packet(data, len)
                      : rtl8139_send_packet(data, len);
}

/* =============================================================================
 * Byte Swap / Endianness
 * =============================================================================
 */
uint16_t htons(uint16_t hostshort) {
    return (hostshort >> 8) | (hostshort << 8);
}
uint16_t ntohs(uint16_t netshort) {
    return htons(netshort);
}
uint32_t htonl(uint32_t hostlong) {
    return ((hostlong & 0xFF) << 24) |
           ((hostlong & 0xFF00) << 8) |
           ((hostlong & 0xFF0000) >> 8) |
           ((hostlong >> 24) & 0xFF);
}
uint32_t ntohl(uint32_t netlong) {
    return htonl(netlong);
}

/* Calculate Internet Checksum */
static uint16_t net_checksum(const void *data, uint32_t len) {
    uint32_t sum = 0;
    const uint16_t *ptr = (const uint16_t*)data;
    
    while (len > 1) {
        sum += *ptr++;
        len -= 2;
    }
    
    if (len > 0) {
        sum += *(const uint8_t*)ptr;
    }
    
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    
    return (uint16_t)(~sum);
}

void kmemcpy(void *dest, const void *src, size_t n) {
    char *d = (char*)dest;
    const char *s = (const char*)src;
    while (n--) *d++ = *s++;
}

void kmemset(void *dest, int val, size_t n) {
    unsigned char *d = (unsigned char*)dest;
    while (n--) *d++ = (unsigned char)val;
}

/* =============================================================================
 * Initialization
 * =============================================================================
 */

/* =============================================================================
 * Network Configuration Loader
 * =============================================================================
 */
static int parse_ip_str(const char *str, uint8_t *ip) {
    int i = 0, j = 0, num = 0;
    while (str[i] && str[i] != '\n' && str[i] != '\r' && j < 4) {
        if (str[i] == '.') {
            ip[j++] = num;
            num = 0;
        } else if (str[i] >= '0' && str[i] <= '9') {
            num = num * 10 + (str[i] - '0');
        } else {
            break; /* Invalid char */
        }
        i++;
    }
    if (j < 4) ip[j] = num;
    return 1;
}

void net_load_config(void) {
    /* Default settings — QEMU user networking defaults (used if DHCP fails) */
    g_local_ip    = 0x0A00020F; /* 10.0.2.15  — QEMU SLIRP default */
    g_subnet_mask = 0xFFFFFF00; /* 255.255.255.0 */
    g_gateway_ip  = 0x0A000202; /* 10.0.2.2   — QEMU SLIRP gateway/host */
    g_dns_ip      = 0x08080808; /* 8.8.8.8 */
    
    int fd = vfs_open("/disk/fat0/etc/network/net.cfg", 0);
    if (fd < 0) {
        kdbg("net", "Config not found, attempting to create default at /disk/fat0/etc/network/net.cfg");
        vfs_mkdir("/disk/fat0/etc");
        vfs_mkdir("/disk/fat0/etc/network");
        vfs_create("/disk/fat0/etc/network/net.cfg");
        int wfd = vfs_open("/disk/fat0/etc/network/net.cfg", 0);
        if (wfd >= 0) {
            static const char DEF[] = "DHCP=1\nIP=10.0.2.15\nMASK=255.255.255.0\nGW=10.0.2.2\nDNS=8.8.8.8\n";
            vfs_write(wfd, DEF, sizeof(DEF) - 1);
            vfs_close(wfd);
        }
    } else {
        char buf[256];
        int bytes = vfs_read(fd, buf, sizeof(buf) - 1);
        vfs_close(fd);
        if (bytes > 0) {
            buf[bytes] = '\0';
            
            /* Simple line-by-line parsing */
            char *line = buf;
            while (*line) {
                if (line[0] == 'I' && line[1] == 'P' && line[2] == '=') {
                    uint8_t ip[4]; parse_ip_str(line + 3, ip);
                    g_local_ip = (ip[0] << 24) | (ip[1] << 16) | (ip[2] << 8) | ip[3];
                } else if (line[0] == 'M' && line[1] == 'A' && line[2] == 'S' && line[3] == 'K' && line[4] == '=') {
                    uint8_t ip[4]; parse_ip_str(line + 5, ip);
                    g_subnet_mask = (ip[0] << 24) | (ip[1] << 16) | (ip[2] << 8) | ip[3];
                } else if (line[0] == 'G' && line[1] == 'W' && line[2] == '=') {
                    uint8_t ip[4]; parse_ip_str(line + 3, ip);
                    g_gateway_ip = (ip[0] << 24) | (ip[1] << 16) | (ip[2] << 8) | ip[3];
                } else if (line[0] == 'D' && line[1] == 'N' && line[2] == 'S' && line[3] == '=') {
                    uint8_t ip[4]; parse_ip_str(line + 4, ip);
                    g_dns_ip = (ip[0] << 24) | (ip[1] << 16) | (ip[2] << 8) | ip[3];
                } else if (line[0] == 'D' && line[1] == 'H' && line[2] == 'C' && line[3] == 'P' && line[4] == '=') {
                    g_use_dhcp = line[5] != '0';
                }
                
                /* Skip to next line */
                while (*line && *line != '\n') line++;
                if (*line == '\n') line++;
            }
        }
    }
    
    if (g_use_dhcp) {
        kdbg("net", "Config says DHCP=1, starting DHCP discovery...");
        dhcp_discover();
    } else {
        kdbg("net", "Config applied (Static IP): %d.%d.%d.%d", 
            (g_local_ip >> 24) & 0xFF, (g_local_ip >> 16) & 0xFF, (g_local_ip >> 8) & 0xFF, g_local_ip & 0xFF);
    }
}

void net_get_ip(uint8_t *ip_out) {
    ip_out[0] = (g_local_ip >> 24) & 0xFF;
    ip_out[1] = (g_local_ip >> 16) & 0xFF;
    ip_out[2] = (g_local_ip >> 8) & 0xFF;
    ip_out[3] = g_local_ip & 0xFF;
}

/* =============================================================================
 * net_init() — Ağ Yığınını Başlatır
 * =============================================================================
 */
void net_init(void) {
    g_use_8168 = rtl8168_is_present();
    hw_get_mac(g_my_mac);
    kdbg("net", "network stack on %s", g_use_8168 ? "RTL8168/8111" : "RTL8139");
}

bool net_link_up(void)   { return g_use_8168 ? rtl8168_link_up() : rtl8139_link_up(); }
bool net_uses_dhcp(void) { return g_use_dhcp; }
bool net_is_up(void)     { return net_link_up() && (!g_use_dhcp || dhcp_is_bound()); }

const char *net_nic_name(void) {
    return g_use_8168 ? "RTL8168" : "RTL8139";
}

uint32_t net_random(void) {
    static uint32_t state = 0x9E3779B9u;
    uint32_t lo, hi;
    uint32_t fl = irq_save();
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    state ^= lo ^ (hi << 13) ^ (timer_get_uptime_ms() * 2654435761u);
    if (state == 0) state = 0x9E3779B9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    uint32_t r = state * 2654435769u;
    irq_restore(fl);
    return r;
}

void net_get_mac(uint8_t out[6]) {
    for (int i = 0; i < 6; i++) out[i] = g_my_mac[i];
}

/* =============================================================================
 * netd — ağ işleme thread'i
 * =============================================================================
 * Eskiden paketler GUI ile aynı döngüde (PID 0) işleniyordu: GUI bir işi
 * beklerken (ör. terminalde çalışan bir program) ağ trafiği de duruyordu.
 * Artık kendi thread'inde çalışır; NIC kesmesi kuyruğa paket koyunca netd
 * hemen uyandırılır, aksi halde TCP zamanlayıcıları için 10 ms'de bir döner.
 */
static task_t * volatile g_netd = 0;

static void arp_release(uint32_t ip, const uint8_t *mac);

static void netd_main(void) {
    for (;;) {
        net_poll();
        tcp_timer_poll();
        dhcp_poll();
        arp_release(0, NULL);
        task_sleep_ms(10);
    }
}

void net_start_daemon(void) {
    if (g_netd) return;
    g_netd = kthread_create(netd_main, "netd");
    if (!g_netd) kerr("net", "cannot start netd thread; networking disabled");
}

/* IRQ bağlamından çağrılır: uyuyan netd'yi beklemeden çalıştır */
static inline void netd_wake(void) {
    task_t *t = g_netd;
    if (t && t->state == TASK_STATE_WAITING) task_make_ready(t);
}

#define NET_RX_QUEUE_SIZE 128
#define NET_MAX_PACKET_LEN 1514

typedef struct {
    uint32_t len;
    bool     local;      /* loopback: paketi bu makine üretti */
    uint8_t data[NET_MAX_PACKET_LEN];
} net_rx_packet_t;

static net_rx_packet_t g_net_rx_queue[NET_RX_QUEUE_SIZE];
static uint32_t g_net_rx_head = 0;
static uint32_t g_net_rx_tail = 0;
static uint32_t g_net_rx_count = 0;

/* =============================================================================
 * Receive Entry Point (Called from RTL8139 Driver - IRQ Context)
 * =============================================================================
 */
static void net_enqueue(const uint8_t *packet, uint32_t len, bool local) {
    if (len < sizeof(eth_hdr_t) || len > NET_MAX_PACKET_LEN) {
        g_net_rx_dropped++;
        return;
    }
    
    g_net_rx_packets++;
    g_net_rx_bytes += len;
    pcap_capture(packet, len);
    
    /* Enqueue to ring buffer (atomic) */
    uint32_t cpu_flags = irq_save();
    
    if (g_net_rx_count < NET_RX_QUEUE_SIZE) {
        net_rx_packet_t *p = &g_net_rx_queue[g_net_rx_tail];
        p->len = len;
        p->local = local;
        kmemcpy(p->data, packet, len);
        g_net_rx_tail = (g_net_rx_tail + 1) % NET_RX_QUEUE_SIZE;
        g_net_rx_count++;
    } else {
        g_net_rx_dropped++;
    }

    irq_restore(cpu_flags);
    netd_wake();
}

void net_receive_packet(const uint8_t *packet, uint32_t len) {
    net_enqueue(packet, len, false);
}

/* =============================================================================
 * Network Polling (Called from Kernel Idle/Task Context)
 * =============================================================================
 */
void net_poll(void) {
    uint32_t cpu_flags;
    
    /* Process all packets in the RX queue */
    while (1) {
        cpu_flags = irq_save();
        if (g_net_rx_count == 0) {
            irq_restore(cpu_flags);
            break; /* Queue empty */
        }
        
        /* Dequeue one packet */
        net_rx_packet_t pkt;
        pkt.len = g_net_rx_queue[g_net_rx_head].len;
        pkt.local = g_net_rx_queue[g_net_rx_head].local;
        kmemcpy(pkt.data, g_net_rx_queue[g_net_rx_head].data, pkt.len);
        
        g_net_rx_head = (g_net_rx_head + 1) % NET_RX_QUEUE_SIZE;
        g_net_rx_count--;
        irq_restore(cpu_flags);
        
        /* Process packet OUTSIDE of IRQ context */
        if (pkt.len < sizeof(eth_hdr_t)) continue; /* Underflow koruması */
        eth_hdr_t *eth = (eth_hdr_t*)pkt.data;
        uint16_t etype = ntohs(eth->ethertype);

        if (etype == 0x0806) { /* ARP */
            arp_receive((const arp_hdr_t*)(pkt.data + sizeof(eth_hdr_t)), pkt.len - sizeof(eth_hdr_t));
        } else if (etype == 0x0800) { /* IPv4 */
            ipv4_receive_from((const ipv4_hdr_t*)(pkt.data + sizeof(eth_hdr_t)), pkt.len - sizeof(eth_hdr_t),
                              pkt.local ? NULL : eth->src_mac);
        }
    }
}

/* =============================================================================
 * Ethernet Transmission
 * =============================================================================
 */
void eth_send(const uint8_t *dest_mac, uint16_t ethertype, const uint8_t *payload, uint32_t len) {
    uint32_t frame_len = sizeof(eth_hdr_t) + len;
    if (frame_len > NET_MAX_PACKET_LEN) return;   /* 14 başlık + 1500 yük */
    
    uint8_t *frame = kmalloc(frame_len);
    if (!frame) return;
    
    eth_hdr_t *eth = (eth_hdr_t*)frame;
    kmemcpy(eth->dest_mac, dest_mac, 6);
    kmemcpy(eth->src_mac, g_my_mac, 6);
    eth->ethertype = htons(ethertype);
    
    kmemcpy(frame + sizeof(eth_hdr_t), payload, len);
    
    g_net_tx_packets++;
    g_net_tx_bytes += frame_len;
    pcap_capture(frame, frame_len);
    
    hw_send(frame, frame_len);
    
    /* In a real OS we should use kfree(frame), but kmalloc/kfree needs to work perfectly.
       For now, we just pass the frame to the driver. Our kheap handles kfree. */
    kfree(frame);
}

/* =============================================================================
 * ARP (Address Resolution Protocol)
 * =============================================================================
 */

#define ARP_CACHE_SIZE  32
#define ARP_LIFETIME_MS 120000      /* bu süre sesi çıkmayan aygıt yeniden sorulur */
#define ARP_HOLD_MAX    8
#define ARP_HOLD_MS     1000

typedef struct {
    uint32_t ip;
    uint8_t  mac[6];
    bool     valid;
    uint32_t seen_ms;
} arp_cache_entry_t;

static arp_cache_entry_t arp_cache[ARP_CACHE_SIZE];

/* Hedefin MAC'i henüz bilinmeyen paketler. Gönderen beklemez: netd uyusaydı beklediği
 * ARP yanıtını da kendisi işleyemez, bütün ağ dururdu. */
static struct { uint8_t *pkt; uint32_t len, hop, ms; } g_arp_hold[ARP_HOLD_MAX];

/* pkt'nin sahipliğini alır; yer yoksa en eski paket düşer (TCP yeniden yollar) */
static void arp_hold(uint32_t hop, uint8_t *pkt, uint32_t len) {
    uint32_t now = timer_get_uptime_ms(), fl = irq_save();
    int k = 0;
    for (int i = 0; i < ARP_HOLD_MAX; i++) {
        if (!g_arp_hold[i].pkt) { k = i; break; }
        if (now - g_arp_hold[i].ms > now - g_arp_hold[k].ms) k = i;
    }
    uint8_t *old = g_arp_hold[k].pkt;
    g_arp_hold[k].pkt = pkt;
    g_arp_hold[k].len = len;
    g_arp_hold[k].hop = hop;
    g_arp_hold[k].ms  = now;
    irq_restore(fl);
    if (old) kfree(old);
}

/* mac != NULL: ip'yi bekleyenleri yolla; NULL: süresi dolanları at */
static void arp_release(uint32_t ip, const uint8_t *mac) {
    for (int i = 0; i < ARP_HOLD_MAX; i++) {
        uint32_t fl = irq_save(), len = g_arp_hold[i].len, hop = g_arp_hold[i].hop;
        uint8_t *pkt = g_arp_hold[i].pkt;
        if (pkt && (mac ? hop == ip : timer_get_uptime_ms() - g_arp_hold[i].ms > ARP_HOLD_MS)) g_arp_hold[i].pkt = NULL;
        else pkt = NULL;
        irq_restore(fl);
        if (!pkt) continue;
        if (mac) eth_send(mac, 0x0800, pkt, len);
        else kdbg("net", "no ARP answer from %d.%d.%d.%d; packet dropped", hop >> 24, (hop >> 16) & 0xFF, (hop >> 8) & 0xFF, hop & 0xFF);
        kfree(pkt);
    }
}

static void arp_learn(uint32_t ip, const uint8_t *mac, bool add) {
    if (!ip || ip == g_local_ip) return;             /* adres yoklaması (RFC 5227) ya da bizim adresimiz */
    uint32_t now = timer_get_uptime_ms(), fl = irq_save();
    int k = -1, spare = 0;                           /* spare: boş, yoksa en uzun süredir susan */
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) { k = i; break; }
        if (!arp_cache[spare].valid) continue;
        if (!arp_cache[i].valid || now - arp_cache[i].seen_ms > now - arp_cache[spare].seen_ms) spare = i;
    }
    if (k < 0 && add) k = spare;
    if (k >= 0) {
        arp_cache[k].ip = ip;
        kmemcpy(arp_cache[k].mac, mac, 6);
        arp_cache[k].seen_ms = now;
        arp_cache[k].valid = true;
    }
    irq_restore(fl);
    if (k >= 0) arp_release(ip, mac);
}

void arp_receive(const arp_hdr_t *arp, uint32_t len) {
    if (len < sizeof(arp_hdr_t)) return;
    
    if (ntohs(arp->hw_type) != 1 || ntohs(arp->proto_type) != 0x0800) return;
    
    uint16_t opcode = ntohs(arp->opcode);
    uint32_t sender_ip = ntohl(arp->sender_ip);
    uint32_t target_ip = ntohl(arp->target_ip);
    
    /* Tanınan aygıt her pakette tazelenir; yenisi yalnızca bizimle konuşuyorsa eklenir */
    arp_learn(sender_ip, arp->sender_mac, target_ip == g_local_ip);
    
    if (opcode == 1 && target_ip == g_local_ip) { /* Request for us */
        arp_send_reply(arp->sender_mac, sender_ip);
    }
}

void arp_request(const uint8_t *target_ip) {
    arp_hdr_t req;
    req.hw_type    = htons(1);
    req.proto_type = htons(0x0800);
    req.hw_len     = 6;
    req.proto_len  = 4;
    req.opcode     = htons(1); /* Request */
    
    uint8_t my_mac[6];
    hw_get_mac(my_mac);
    kmemcpy(req.sender_mac, my_mac, 6);
    req.sender_ip  = htonl(g_local_ip);
    
    kmemset(req.target_mac, 0, 6);
    req.target_ip  = htonl((target_ip[0] << 24) | (target_ip[1] << 16) | (target_ip[2] << 8) | target_ip[3]);
    
    uint8_t bcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    eth_send(bcast_mac, 0x0806, (uint8_t*)&req, sizeof(arp_hdr_t));
}

bool arp_resolve(const uint8_t *ip, uint8_t *mac_out) {
    uint32_t target_ip = (ip[0] << 24) | (ip[1] << 16) | (ip[2] << 8) | ip[3];
    uint32_t fl = irq_save();
    bool found = false;
    for (int i = 0; i < ARP_CACHE_SIZE && !found; i++) {
        if (!arp_cache[i].valid || arp_cache[i].ip != target_ip) continue;
        if (timer_get_uptime_ms() - arp_cache[i].seen_ms > ARP_LIFETIME_MS) break;
        kmemcpy(mac_out, arp_cache[i].mac, 6);
        found = true;
    }
    irq_restore(fl);
    return found;
}

void arp_send_reply(const uint8_t *target_mac, uint32_t target_ip) {
    arp_hdr_t reply;
    reply.hw_type    = htons(1);
    reply.proto_type = htons(0x0800);
    reply.hw_len     = 6;
    reply.proto_len  = 4;
    reply.opcode     = htons(2); /* ARP Reply */
    
    kmemcpy(reply.sender_mac, g_my_mac, 6);
    reply.sender_ip  = htonl(g_local_ip);
    
    kmemcpy(reply.target_mac, target_mac, 6);
    reply.target_ip  = htonl(target_ip);
    
    eth_send(target_mac, 0x0806, (uint8_t*)&reply, sizeof(arp_hdr_t));
}

/* =============================================================================
 * IPv4
 * =============================================================================
 */

static uint32_t g_ping_target = 0;      /* net_ping()'in yanıt beklediği adres */

void ipv4_receive_from(const ipv4_hdr_t *ipv4, uint32_t len, const uint8_t *src_mac) {
    if (len < sizeof(ipv4_hdr_t)) return;
    uint8_t ihl = (ipv4->ihl_version & 0x0F) * 4;
    if (ihl < sizeof(ipv4_hdr_t) || len < ihl) return;
    
    /* Validate IPv4 Header Checksum */
    if (net_checksum(ipv4, ihl) != 0xFFFF && net_checksum(ipv4, ihl) != 0x0000) {
        kdbg("net", "dropped packet: bad IPv4 checksum");
        return;
    }
    
    /* Verify Destination IP */
    uint32_t dst = ntohl(ipv4->dest_ip);
    if (dst != g_local_ip && dst != 0xFFFFFFFF && (dst >> 24) != 127) {
        return; /* Not for us */
    }

    /* src_mac == NULL: loopback. Kablodan gelen bir paket ise 127.x veya bizim
     * adresimizi taşıyamaz (sahte kaynak ile yerel servislere erişim denemesi). */
    if (src_mac) {
        uint32_t src = ntohl(ipv4->src_ip);
        if ((dst >> 24) == 127 || (src >> 24) == 127 || src == g_local_ip) {
            g_net_rx_dropped++;
            return;
        }
    }
    
    /* Parçalar birleştirilmiyor. Tek başına işlenen bir parçanın port alanı gerçek port
     * değildir; güvenlik duvarını yanıltmasın diye hepsi atılır. */
    if (ntohs(ipv4->frag_offset) & 0x3FFF) {
        g_net_rx_dropped++;
        return;
    }

    /* Ethernet frames might be padded to 60 bytes. We MUST use IPv4 total_len! */
    uint16_t actual_total_len = ntohs(ipv4->total_len);
    if (actual_total_len > len) actual_total_len = len; /* Fallback for truncated frames */
    if (actual_total_len < ihl) return;
    
    const uint8_t *payload = (const uint8_t*)ipv4 + ihl;
    uint32_t payload_len = actual_total_len - ihl;
    
    /* Firewall Check */
    uint16_t dest_port = 0;
    uint32_t from = ntohl(ipv4->src_ip);
    bool known = !src_mac;          /* bu makinenin içi ya da bizim başlattığımız bir konuşmanın yanıtı */
    if (ipv4->protocol == 17 && payload_len >= sizeof(udp_hdr_t)) {
        const udp_hdr_t *udp = (const udp_hdr_t*)payload;
        dest_port = ntohs(udp->dest_port);
        known = known || udp_expects(from, ntohs(udp->src_port), dest_port);
    } else if (ipv4->protocol == 6 && payload_len >= sizeof(tcp_hdr_t)) {
        const tcp_hdr_t *tcp = (const tcp_hdr_t*)payload;
        dest_port = ntohs(tcp->dest_port);
        known = known || tcp_is_connected(from, ntohs(tcp->src_port), dest_port);
    } else if (ipv4->protocol == 1 && payload_len >= sizeof(icmp_hdr_t)) {
        known = known || (((const icmp_hdr_t*)payload)->type == 0 && from == g_ping_target);
    }
    
    if (!fw_check_packet(from, src_mac, ipv4->protocol, dest_port, false, known)) {
        g_net_rx_dropped++;
        return; /* Dropped by Firewall */
    }
    
    if (ipv4->protocol == 1) { /* ICMP */
        icmp_receive(ipv4, (const icmp_hdr_t*)payload, payload_len);
    } else if (ipv4->protocol == 17) { /* UDP */
        udp_receive((const uint8_t*)ipv4, (const udp_hdr_t*)payload, payload_len);
    } else if (ipv4->protocol == 6) { /* TCP */
        extern void tcp_receive(const uint8_t *packet, uint32_t len, uint32_t src_ip, uint32_t dest_ip);
        tcp_receive(payload, payload_len, ntohl(ipv4->src_ip), ntohl(ipv4->dest_ip));
    } else {
        // kdbg("net", "Unhandled Protocol: %d", ipv4->protocol);
    }
}

/* DHCP'den adres alınmadan önce kaynak 0.0.0.0'dır (RFC 2131 4.1). Uydurma bir adresle
 * gelen istek, ağ geçidi Linux ise ters yol denetimine (rp_filter) takılıp yanıtsız kalır. */
uint32_t net_source_ip(uint32_t dst) {
    return (dst == 0xFFFFFFFFu && g_use_dhcp && !dhcp_is_bound()) ? 0 : g_local_ip;
}

void net_ipv4_send(const uint8_t *target_ip, uint8_t protocol, const uint8_t *payload, uint32_t payload_len) {
    uint32_t ipv4_total_len = sizeof(ipv4_hdr_t) + payload_len;
    uint8_t *ipv4_packet = kmalloc(ipv4_total_len);
    if (!ipv4_packet) return;
    
    static uint16_t ipv4_id = 1000;
    
    ipv4_hdr_t *ipv4 = (ipv4_hdr_t*)ipv4_packet;
    ipv4->ihl_version = 0x45; /* IPv4, 20 bytes header */
    ipv4->tos         = 0;
    ipv4->total_len   = htons(ipv4_total_len);
    ipv4->id          = htons(ipv4_id++);
    ipv4->frag_offset = htons(0x4000); /* Set DF (Don't Fragment) bit */
    ipv4->ttl         = 64;
    ipv4->protocol    = protocol;
    ipv4->checksum    = 0;
    ipv4->src_ip      = htonl(net_source_ip(((uint32_t)target_ip[0] << 24) | (target_ip[1] << 16) | (target_ip[2] << 8) | target_ip[3]));
    ipv4->dest_ip     = htonl((target_ip[0] << 24) | (target_ip[1] << 16) | (target_ip[2] << 8) | target_ip[3]);
    
    ipv4->checksum    = net_checksum(ipv4, sizeof(ipv4_hdr_t));
    
    kmemcpy(ipv4_packet + sizeof(ipv4_hdr_t), payload, payload_len);

    uint32_t dest_ip_u32 = ntohl(ipv4->dest_ip);

    /* Giden (outbound) Firewall kontrolü: OUT/BOTH kurallarında adres alanı
     * uzak (hedef) IP ile, port alanı hedef port ile eşleştirilir. */
    {
        uint16_t out_port = 0;
        if (protocol == 17 && payload_len >= sizeof(udp_hdr_t)) {
            out_port = ntohs(((const udp_hdr_t*)payload)->dest_port);
        } else if (protocol == 6 && payload_len >= sizeof(tcp_hdr_t)) {
            out_port = ntohs(((const tcp_hdr_t*)payload)->dest_port);
        }
        if (!fw_check_packet(dest_ip_u32, NULL, protocol, out_port, true, false)) {
            kfree(ipv4_packet);
            return; /* Dropped by Firewall (outbound) */
        }
    }

    /* Loopback: 127.0.0.0/8 veya kendi adresimiz. Paket doğrudan işlenmez,
     * netd'nin kuyruğuna konur; aksi halde gönderen fonksiyon bitmeden yanıt
     * işlenir (iç içe TCP durum makinesi, derin stack). */
    if (dest_ip_u32 == g_local_ip || (dest_ip_u32 >> 24) == 127) {
        uint32_t frame_len = sizeof(eth_hdr_t) + ipv4_total_len;
        uint8_t *frame = (frame_len <= NET_MAX_PACKET_LEN) ? kmalloc(frame_len) : NULL;
        if (frame) {
            eth_hdr_t *eth = (eth_hdr_t*)frame;
            kmemcpy(eth->dest_mac, g_my_mac, 6);
            kmemcpy(eth->src_mac, g_my_mac, 6);
            eth->ethertype = htons(0x0800);
            kmemcpy(frame + sizeof(eth_hdr_t), ipv4_packet, ipv4_total_len);
            net_enqueue(frame, frame_len, true);
            kfree(frame);
        }
        kfree(ipv4_packet);
        return;
    }

    /* Routing: If not in local subnet, send to gateway */
    uint32_t next_hop_ip_u32;
    if ((dest_ip_u32 & g_subnet_mask) != (g_local_ip & g_subnet_mask)) {
        next_hop_ip_u32 = g_gateway_ip;
    } else {
        next_hop_ip_u32 = dest_ip_u32;
    }
    
    uint8_t next_hop[4];
    next_hop[0] = (next_hop_ip_u32 >> 24) & 0xFF;
    next_hop[1] = (next_hop_ip_u32 >> 16) & 0xFF;
    next_hop[2] = (next_hop_ip_u32 >> 8) & 0xFF;
    next_hop[3] = next_hop_ip_u32 & 0xFF;
    
    uint8_t target_mac[6];
    if (dest_ip_u32 == 0xFFFFFFFF) {
        /* Broadcast */
        for (int i=0; i<6; i++) target_mac[i] = 0xFF;
        eth_send(target_mac, 0x0800, ipv4_packet, ipv4_total_len);
    } else {
        if (!arp_resolve(next_hop, target_mac)) {
            arp_hold(next_hop_ip_u32, ipv4_packet, ipv4_total_len);     /* yanıt gelince arp_learn() yollar */
            arp_request(next_hop);
            return;
        }
        eth_send(target_mac, 0x0800, ipv4_packet, ipv4_total_len);
    }
    
    kfree(ipv4_packet);
}

/* =============================================================================
 * ICMP (Internet Control Message Protocol) - Ping Responder
 * =============================================================================
 */
#define PING_ID 0x1337
static volatile uint32_t g_ping_received = 0;   /* net_ping()'in gönderdiklerine gelen yanıtlar */
static volatile uint32_t g_ping_last_seq = 0;   /* yanıtı gelen en son sıra numarası */

/* Bu makinenin kendisi: 127.0.0.0/8 veya kendi adresimiz */
static bool ip_is_local(uint32_t ip) { return ip == g_local_ip || (ip >> 24) == 127; }

void icmp_receive(const ipv4_hdr_t *ipv4, const icmp_hdr_t *icmp, uint32_t len) {
    if (len < sizeof(icmp_hdr_t)) return;
    
    if (icmp->type == 8 && icmp->code == 0) { /* Echo Request */
        /* Silently handle ping requests from others */

        /* Construct ICMP Reply payload (header + data) */
        uint8_t *reply_payload = kmalloc(len);
        if (!reply_payload) return;
        
        kmemcpy(reply_payload, icmp, len);
        icmp_hdr_t *reply_icmp = (icmp_hdr_t*)reply_payload;
        reply_icmp->type = 0; /* Echo Reply */
        reply_icmp->checksum = 0;
        reply_icmp->checksum = net_checksum(reply_payload, len);
        
        /* Kendi kendimize ping: yanıt kabloya değil loopback'e gider */
        uint32_t from = ntohl(ipv4->src_ip);
        if (ip_is_local(from)) {
            uint8_t to[4] = { (uint8_t)(from >> 24), (uint8_t)(from >> 16), (uint8_t)(from >> 8), (uint8_t)from };
            net_ipv4_send(to, 1, reply_payload, len);
            kfree(reply_payload);
            return;
        }

        if (!fw_check_packet(from, NULL, 1, 0, true, false)) {      /* giden icmp kuralı */
            kfree(reply_payload);
            return;
        }

        /* Construct IPv4 Header for Reply */
        uint32_t ipv4_total_len = sizeof(ipv4_hdr_t) + len;
        uint8_t *ipv4_packet = kmalloc(ipv4_total_len);
        if (!ipv4_packet) {
            kfree(reply_payload);
            return;
        }
        
        ipv4_hdr_t *reply_ipv4 = (ipv4_hdr_t*)ipv4_packet;
        reply_ipv4->ihl_version = 0x45; /* IPv4, 20 bytes header */
        reply_ipv4->tos         = 0;
        reply_ipv4->total_len   = htons(ipv4_total_len);
        reply_ipv4->id          = htons(0x1337);
        reply_ipv4->frag_offset = 0;
        reply_ipv4->ttl         = 64;
        reply_ipv4->protocol    = 1; /* ICMP */
        reply_ipv4->checksum    = 0;
        reply_ipv4->src_ip      = htonl(g_local_ip);
        reply_ipv4->dest_ip     = ipv4->src_ip;
        
        reply_ipv4->checksum    = net_checksum(reply_ipv4, sizeof(ipv4_hdr_t));
        
        kmemcpy(ipv4_packet + sizeof(ipv4_hdr_t), reply_payload, len);
        
        /* Send it out over Ethernet to the sender's MAC address */
        const eth_hdr_t *original_eth = (const eth_hdr_t*)((const uint8_t*)ipv4 - sizeof(eth_hdr_t));
        eth_send(original_eth->src_mac, 0x0800, ipv4_packet, ipv4_total_len);
        
        kfree(ipv4_packet);
        kfree(reply_payload);
    } else if (icmp->type == 0 && icmp->code == 0 && ntohs(icmp->identifier) == PING_ID &&
               len >= sizeof(icmp_hdr_t) + sizeof(uint32_t)) { /* Echo Reply */
        g_ping_received++;
        g_ping_last_seq = ntohs(icmp->sequence);
        uint32_t from = ntohl(ipv4->src_ip);
        if (ip_is_local(from)) from = g_ping_target;      /* 127.0.0.1'e ping, 127.0.0.1 görünsün */
        uint32_t *payload_ptr = (uint32_t*)((uint8_t*)icmp + sizeof(icmp_hdr_t));
        uint32_t send_time = *payload_ptr;
        uint32_t recv_time = timer_get_uptime_ms();
        uint32_t rtt = (recv_time >= send_time) ? (recv_time - send_time) : 0;
        
        serial_printf("%u bytes from %d.%d.%d.%d: icmp_seq=%u ttl=%u time=%u ms\n", len,
            (from >> 24) & 0xFF, (from >> 16) & 0xFF, (from >> 8) & 0xFF, from & 0xFF,
            ntohs(icmp->sequence), ipv4->ttl, rtt);
    }
}

/* =============================================================================
 * Utilities
 * =============================================================================
 */
bool net_parse_ip(const char *ip_str, uint8_t *ip_out) {
    int octet = 0;
    int val = 0;
    bool digit_found = false;
    
    while (*ip_str) {
        if (*ip_str >= '0' && *ip_str <= '9') {
            val = val * 10 + (*ip_str - '0');
            digit_found = true;
            if (val > 255) return false;
        } else if (*ip_str == '.') {
            if (!digit_found || octet >= 3) return false;
            ip_out[octet++] = (uint8_t)val;
            val = 0;
            digit_found = false;
        } else {
            return false;
        }
        ip_str++;
    }
    
    if (!digit_found || octet != 3) return false;
    ip_out[octet] = (uint8_t)val;
    return true;
}

/* =============================================================================
 * Ping Client (Echo Request)
 * =============================================================================
 */

bool net_ping(const uint8_t target_ip[4], uint32_t count, uint32_t *sent, uint32_t *received) {
    uint32_t dst = ((uint32_t)target_ip[0] << 24) | ((uint32_t)target_ip[1] << 16) |
                   ((uint32_t)target_ip[2] << 8) | target_ip[3];
    *sent = *received = 0;

    /* Uzak adres: ağ geçidi ya da hedef ARP'a yanıt vermiyorsa hemen bildir */
    if (!ip_is_local(dst)) {
        uint32_t hop = ((dst & g_subnet_mask) != (g_local_ip & g_subnet_mask)) ? g_gateway_ip : dst;
        uint8_t next_hop[4] = { (uint8_t)(hop >> 24), (uint8_t)(hop >> 16), (uint8_t)(hop >> 8), (uint8_t)hop };
        uint8_t mac[6];
        if (!arp_resolve(next_hop, mac)) {
            arp_request(next_hop);
            for (int w = 0; !arp_resolve(next_hop, mac); w++) {
                if (w >= 100) return false;          /* 1 sn: ARP yanıtı yok */
                task_sleep_ms(10);
            }
        }
    }

    g_ping_target   = dst;
    g_ping_received = 0;
    g_ping_last_seq = 0;
    shell_interrupt_requested = false;

    uint32_t seq = 0;
    while (seq < count && !shell_interrupt_requested) {
        seq++;
        uint8_t pkt[sizeof(icmp_hdr_t) + 56] __attribute__((aligned(4)));
        icmp_hdr_t *icmp = (icmp_hdr_t*)pkt;
        uint8_t *payload = pkt + sizeof(icmp_hdr_t);
        icmp->type       = 8;                        /* Echo Request */
        icmp->code       = 0;
        icmp->identifier = htons(PING_ID);
        icmp->sequence   = htons((uint16_t)seq);
        icmp->checksum   = 0;
        for (uint32_t i = 0; i < 56; i++) payload[i] = 'A' + (i % 26);
        *(uint32_t*)payload = timer_get_uptime_ms(); /* gidiş-dönüş süresi için */
        icmp->checksum   = net_checksum(pkt, sizeof(pkt));
        net_ipv4_send(target_ip, 1, pkt, sizeof(pkt));

        /* Saniyede bir paket; sonuncunun yanıtı gelince beklemeden bit */
        for (int w = 0; w < 100 && !shell_interrupt_requested; w++) {
            if (seq == count && g_ping_last_seq == seq) break;
            task_sleep_ms(10);
        }
        if (g_ping_last_seq != seq && !shell_interrupt_requested)
            serial_printf("Request timeout for icmp_seq=%u\n", seq);
    }

    *sent = seq;
    *received = g_ping_received;
    shell_interrupt_requested = false;
    return true;
}
